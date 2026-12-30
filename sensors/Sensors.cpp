/*
 * Copyright (C) 2016 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "Sensors.h"

#include <android-base/logging.h>
#include <sensors/convert.h>

#include <cstring>
#include <memory>

namespace android {
namespace hardware {
namespace sensors {
namespace V1_0 {
namespace implementation {

static Result ResultFromStatus(status_t err) {
    switch (err) {
        case OK:
            return Result::OK;
        case PERMISSION_DENIED:
            return Result::PERMISSION_DENIED;
        case NO_MEMORY:
            return Result::NO_MEMORY;
        case BAD_VALUE:
            return Result::BAD_VALUE;
        default:
            return Result::INVALID_OPERATION;
    }
}

Sensors::Sensors()
    : mInitCheck(NO_INIT),
      mSensorModule(nullptr),
      mSensorDevice(nullptr) {
    const hw_module_t *hwModule = nullptr;
    status_t err = hw_get_module(SENSORS_HARDWARE_MODULE_ID, &hwModule);
    if (err == OK && hwModule != nullptr) {
        mSensorModule = reinterpret_cast<sensors_module_t *>(
                const_cast<hw_module_t *>(hwModule));
    } else if (err == OK) {
        err = UNKNOWN_ERROR;
    }

    if (err != OK) {
        LOG(ERROR) << "Couldn't load "
                   << SENSORS_HARDWARE_MODULE_ID
                   << " module ("
                   << strerror(-err)
                   << ")";
        mInitCheck = err;
        return;
    }

    err = sensors_open_1(&mSensorModule->common, &mSensorDevice);
    if (err != OK || mSensorDevice == nullptr) {
        LOG(ERROR) << "Couldn't open device for module "
                   << SENSORS_HARDWARE_MODULE_ID
                   << " ("
                   << strerror(-err)
                   << ")";
        mInitCheck = (err != OK) ? err : UNKNOWN_ERROR;
        return;
    }

    CHECK_GE(getHalDeviceVersion(), SENSORS_DEVICE_API_VERSION_1_3);

    if (getHalDeviceVersion() == SENSORS_DEVICE_API_VERSION_1_4) {
        if (mSensorDevice->inject_sensor_data == nullptr) {
            LOG(ERROR) << "HAL specifies version 1.4, but does not implement inject_sensor_data()";
        }
        if (mSensorModule->set_operation_mode == nullptr) {
            LOG(ERROR) << "HAL specifies version 1.4, but does not implement set_operation_mode()";
        }
    }

    {
        std::lock_guard<std::mutex> lock(mControlLock);
        loadSensorMetadataLocked();
    }

    mInitCheck = OK;
}

status_t Sensors::initCheck() const {
    return mInitCheck;
}

void Sensors::loadSensorMetadataLocked() {
    mSensors.clear();

    sensor_t const *list = nullptr;
    int rawCount = mSensorModule->get_sensors_list(mSensorModule, &list);
    if (rawCount <= 0 || list == nullptr) {
        return;
    }

    const size_t count = static_cast<size_t>(rawCount);
    for (size_t i = 0; i < count; ++i) {
        const sensor_t &src = list[i];
        SensorState state;
        state.reportingMode = src.flags & REPORTING_MODE_MASK;
        state.fifoMaxEventCount = src.fifoMaxEventCount;
        state.minDelayNs = (src.minDelay > 0) ? (static_cast<int64_t>(src.minDelay) * 1000LL) : 0;
        state.maxDelayNs = (src.maxDelay > 0) ? (static_cast<int64_t>(src.maxDelay) * 1000LL) : 0;
        mSensors[src.handle] = state;
    }
}

Return<void> Sensors::getSensorsList(getSensorsList_cb _hidl_cb) {
    hidl_vec<SensorInfo> out;

    {
        std::lock_guard<std::mutex> lock(mControlLock);
        sensor_t const *list = nullptr;
        int rawCount = mSensorModule->get_sensors_list(mSensorModule, &list);
        const size_t count = (rawCount > 0 && list != nullptr) ? static_cast<size_t>(rawCount) : 0;

        if (mSensors.empty() && count > 0) {
            loadSensorMetadataLocked();
        }

        out.resize(count);
        for (size_t i = 0; i < count; ++i) {
            convertFromSensor(list[i], &out[i]);
        }
    }

    _hidl_cb(out);
    return Void();
}

int Sensors::getHalDeviceVersion() const {
    if (!mSensorDevice) {
        return -1;
    }
    return mSensorDevice->common.version;
}

Return<Result> Sensors::setOperationMode(OperationMode mode) {
    std::lock_guard<std::mutex> lock(mControlLock);
    if (getHalDeviceVersion() < SENSORS_DEVICE_API_VERSION_1_4 ||
        mSensorModule->set_operation_mode == nullptr) {
        return Result::INVALID_OPERATION;
    }
    return ResultFromStatus(mSensorModule->set_operation_mode(static_cast<uint32_t>(mode)));
}

Return<Result> Sensors::activate(int32_t sensor_handle, bool enabled) {
    std::lock_guard<std::mutex> lock(mControlLock);

    auto it = mSensors.find(sensor_handle);
    if (it == mSensors.end()) {
        return Result::BAD_VALUE;
    }

    SensorState &state = it->second;
    const bool isOneShot = (state.reportingMode == SENSOR_FLAG_ONE_SHOT_MODE);

    // Avoid redundant disable calls once state is known (prevents unnecessary
    // sysfs/trigger writes in the proprietary HAL on already-off sensors).
    // Never short-circuit one-shot sensors since they auto-disable on trigger.
    if (!isOneShot && state.stateKnown && !state.enabled && !enabled) {
        return Result::OK;
    }

    // Prime the blob's internal pollrates[] once before cold-boot activation
    // so HWSensorBase::set_enable() never divides by 0 (infHz) on power-on.
    if (enabled && !isOneShot && !state.halPeriodInitialized) {
        const int64_t seedPeriodNs = state.hasRequestedPeriod
                ? state.requestedPeriodNs
                : (state.maxDelayNs > 0 ? state.maxDelayNs : state.minDelayNs);
        if (seedPeriodNs > 0) {
            status_t seedErr = mSensorDevice->batch(
                    mSensorDevice,
                    sensor_handle,
                    0 /* flags */,
                    seedPeriodNs,
                    state.requestedLatencyNs);
            if (seedErr == OK) {
                state.halPeriodInitialized = true;
            }
        }
    }

    status_t err = mSensorDevice->activate(
            reinterpret_cast<sensors_poll_device_t *>(mSensorDevice),
            sensor_handle,
            enabled ? 1 : 0);
    if (err != OK) {
        return ResultFromStatus(err);
    }

    state.stateKnown = true;
    state.enabled = enabled;

    // Re-apply the requested sampling period after activation while enabled==1.
    // Fixes:
    //  - HWSensorBase::set_enable() skipping set_pollrate() when another client
    //    already holds the underlying HW sensor active.
    //  - LightSensor::set_enable() never replaying cached pollrates on power-on.
    //  - Deferred batch() calls issued while the sensor was disabled.
    if (enabled && !isOneShot && state.hasRequestedPeriod) {
        status_t batchErr = mSensorDevice->batch(
                mSensorDevice,
                sensor_handle,
                0 /* flags */,
                state.requestedPeriodNs,
                state.requestedLatencyNs);
        if (batchErr != OK) {
            LOG(WARNING) << "Post-activate batch() failed for handle "
                         << sensor_handle << " (err=" << batchErr << ")";
        }
    }

    return Result::OK;
}

Return<void> Sensors::poll(int32_t maxCount, poll_cb _hidl_cb) {
    hidl_vec<Event> out;
    hidl_vec<SensorInfo> dynamicSensorsAdded;

    std::unique_ptr<sensors_event_t[]> data;
    int err = android::NO_ERROR;

    {
        std::unique_lock<std::mutex> lock(mPollLock, std::try_to_lock);
        if (!lock.owns_lock()) {
            LOG(ERROR) << "ISensors::poll() re-entry. Exiting.";
            ::exit(-1);
        }

        if (maxCount <= 0) {
            err = android::BAD_VALUE;
        } else {
            int32_t bufferSize = maxCount <= kPollMaxBufferSize ? maxCount : kPollMaxBufferSize;
            data.reset(new sensors_event_t[bufferSize]);
            err = mSensorDevice->poll(
                    reinterpret_cast<sensors_poll_device_t *>(mSensorDevice),
                    data.get(), bufferSize);
        }
    }

    if (err < 0) {
        _hidl_cb(ResultFromStatus(err), out, dynamicSensorsAdded);
        return Void();
    }

    const size_t count = static_cast<size_t>(err);
    for (size_t i = 0; i < count; ++i) {
        if (data[i].type != SENSOR_TYPE_DYNAMIC_SENSOR_META) {
            continue;
        }

        const dynamic_sensor_meta_event_t *dyn = &data[i].dynamic_sensor_meta;
        if (!dyn->connected) {
            continue;
        }

        CHECK(dyn->sensor != nullptr);
        CHECK_EQ(dyn->sensor->handle, dyn->handle);

        SensorInfo info;
        convertFromSensor(*dyn->sensor, &info);
        dynamicSensorsAdded.resize(dynamicSensorsAdded.size() + 1);
        dynamicSensorsAdded[dynamicSensorsAdded.size() - 1] = info;
    }

    out.resize(count);
    convertFromSensorEvents(count, data.get(), &out);

    _hidl_cb(Result::OK, out, dynamicSensorsAdded);
    return Void();
}

Return<Result> Sensors::batch(
        int32_t sensor_handle,
        int64_t sampling_period_ns,
        int64_t max_report_latency_ns) {
    if (sampling_period_ns < 0 || max_report_latency_ns < 0) {
        return Result::BAD_VALUE;
    }

    std::lock_guard<std::mutex> lock(mControlLock);

    auto it = mSensors.find(sensor_handle);
    if (it == mSensors.end()) {
        return Result::BAD_VALUE;
    }

    SensorState &state = it->second;

    // Android Sensor HAL 1.3: batch() on one-shot sensors is a no-op returning OK.
    if (state.reportingMode == SENSOR_FLAG_ONE_SHOT_MODE) {
        return Result::OK;
    }

    // Android Sensor HAL 1.3: sensors without FIFO batching must accept
    // max_report_latency_ns > 0 and treat it as 0 instead of returning -EINVAL.
    const int64_t effectiveLatencyNs =
            (state.fifoMaxEventCount == 0) ? 0 : max_report_latency_ns;

    // Clamp sampling_period_ns to [minDelayNs, maxDelayNs] so ns <= 0 never
    // reaches Gyroscope::set_pollrate() (prevents 1e9f / 0.0f UB).
    int64_t effectivePeriodNs = sampling_period_ns;
    if (state.minDelayNs > 0 && effectivePeriodNs < state.minDelayNs) {
        effectivePeriodNs = state.minDelayNs;
    }
    constexpr int64_t kMaxFallbackPeriodNs = 10LL * 1000LL * 1000LL * 1000LL;
    const int64_t maxPeriodNs = (state.maxDelayNs > 0) ? state.maxDelayNs : kMaxFallbackPeriodNs;
    if (effectivePeriodNs > maxPeriodNs) {
        effectivePeriodNs = maxPeriodNs;
    }

    state.requestedPeriodNs = effectivePeriodNs;
    state.requestedLatencyNs = effectiveLatencyNs;
    state.hasRequestedPeriod = true;

    // Defer forwarding while disabled so Magnetometer/Gyroscope set_pollrate()
    // does not mutate fusion/algo state or poison pollrates[] while powered off.
    if (!state.enabled) {
        return Result::OK;
    }

    status_t err = mSensorDevice->batch(
            mSensorDevice,
            sensor_handle,
            0 /* flags */,
            effectivePeriodNs,
            effectiveLatencyNs);
    if (err == OK) {
        state.halPeriodInitialized = true;
    }
    return ResultFromStatus(err);
}

Return<Result> Sensors::flush(int32_t sensor_handle) {
    std::lock_guard<std::mutex> lock(mControlLock);

    auto it = mSensors.find(sensor_handle);
    if (it == mSensors.end()) {
        return Result::BAD_VALUE;
    }

    const SensorState &state = it->second;
    if (state.reportingMode == SENSOR_FLAG_ONE_SHOT_MODE || !state.enabled) {
        return Result::BAD_VALUE;
    }

    return ResultFromStatus(mSensorDevice->flush(mSensorDevice, sensor_handle));
}

Return<Result> Sensors::injectSensorData(const Event& event) {
    if (getHalDeviceVersion() < SENSORS_DEVICE_API_VERSION_1_4 ||
        mSensorDevice->inject_sensor_data == nullptr) {
        return Result::INVALID_OPERATION;
    }

    sensors_event_t out;
    convertToSensorEvent(event, &out);

    return ResultFromStatus(mSensorDevice->inject_sensor_data(mSensorDevice, &out));
}

Return<void> Sensors::registerDirectChannel(
        const SharedMemInfo& mem, registerDirectChannel_cb _hidl_cb) {
    if (getHalDeviceVersion() < SENSORS_DEVICE_API_VERSION_1_4 ||
        mSensorDevice->register_direct_channel == nullptr ||
        mSensorDevice->config_direct_report == nullptr) {
        _hidl_cb(Result::INVALID_OPERATION, -1);
        return Void();
    }

    sensors_direct_mem_t m;
    if (!convertFromSharedMemInfo(mem, &m)) {
        _hidl_cb(Result::BAD_VALUE, -1);
        return Void();
    }

    int err = mSensorDevice->register_direct_channel(mSensorDevice, &m, -1);
    if (err < 0) {
        _hidl_cb(ResultFromStatus(err), -1);
    } else {
        _hidl_cb(Result::OK, static_cast<int32_t>(err));
    }
    return Void();
}

Return<Result> Sensors::unregisterDirectChannel(int32_t channelHandle) {
    if (getHalDeviceVersion() < SENSORS_DEVICE_API_VERSION_1_4 ||
        mSensorDevice->register_direct_channel == nullptr ||
        mSensorDevice->config_direct_report == nullptr) {
        return Result::INVALID_OPERATION;
    }

    mSensorDevice->register_direct_channel(mSensorDevice, nullptr, channelHandle);
    return Result::OK;
}

Return<void> Sensors::configDirectReport(
        int32_t sensorHandle, int32_t channelHandle, RateLevel rate,
        configDirectReport_cb _hidl_cb) {
    if (getHalDeviceVersion() < SENSORS_DEVICE_API_VERSION_1_4 ||
        mSensorDevice->register_direct_channel == nullptr ||
        mSensorDevice->config_direct_report == nullptr) {
        _hidl_cb(Result::INVALID_OPERATION, -1);
        return Void();
    }

    sensors_direct_cfg_t cfg = {
        .rate_level = convertFromRateLevel(rate)
    };
    if (cfg.rate_level < 0) {
        _hidl_cb(Result::BAD_VALUE, -1);
        return Void();
    }

    int err = mSensorDevice->config_direct_report(
            mSensorDevice, sensorHandle, channelHandle, &cfg);
    if (rate == RateLevel::STOP) {
        _hidl_cb(ResultFromStatus(err), -1);
    } else {
        _hidl_cb(err > 0 ? Result::OK : ResultFromStatus(err), err);
    }
    return Void();
}

// static
void Sensors::convertFromSensorEvents(
        size_t count,
        const sensors_event_t *srcArray,
        hidl_vec<Event> *dstVec) {
    for (size_t i = 0; i < count; ++i) {
        convertFromSensorEvent(srcArray[i], &(*dstVec)[i]);
    }
}

ISensors *HIDL_FETCH_ISensors(const char * /* hal */) {
    Sensors *sensors = new Sensors;
    if (sensors->initCheck() != OK) {
        delete sensors;
        return nullptr;
    }
    return sensors;
}

}  // namespace implementation
}  // namespace V1_0
}  // namespace sensors
}  // namespace hardware
}  // namespace android
