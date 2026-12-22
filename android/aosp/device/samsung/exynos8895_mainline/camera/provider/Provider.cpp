/*
 * AIDL camera provider for a camera3 HAL module (libcamera's Android HAL).
 *
 * AOSP 17 only takes AIDL camera providers and has no hwservicemanager, so
 * the HIDL wrapper around camera3 modules (camera.provider@2.4 legacy) can't
 * be used. This is the same bridge for the V1 AIDL interfaces: the provider
 * loads the module, each ICameraDevice opens a camera3_device_t, and the
 * session passes requests, results and metadata blobs through unchanged.
 * Buffers are handed to the HAL as cloned native handles (the HAL maps the
 * dmabufs itself; no gralloc import).
 */
#define LOG_TAG "camera.provider-libcamera"

#include <dlfcn.h>
#include <cinttypes>
#include <unistd.h>

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/camera/provider/ICameraProviderCallback.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/strings.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <cutils/native_handle.h>
#include <fmq/AidlMessageQueue.h>
#include <hardware/camera3.h>
#include <hardware/camera_common.h>
#include <log/log.h>
#include <system/camera_metadata.h>

using ::aidl::android::hardware::camera::common::CameraDeviceStatus;
using ::aidl::android::hardware::camera::common::CameraResourceCost;
using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::common::TorchModeStatus;
using ::aidl::android::hardware::camera::common::VendorTagSection;
using ::aidl::android::hardware::camera::device::BnCameraDevice;
using ::aidl::android::hardware::camera::device::BnCameraDeviceSession;
using ::aidl::android::hardware::camera::device::BufferCache;
using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::ICameraDevice;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::ICameraDeviceSession;
using ::aidl::android::hardware::camera::device::ICameraInjectionSession;
using ::aidl::android::hardware::camera::device::ICameraOfflineSession;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::camera::provider::BnCameraProvider;
using ::aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using ::aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using ::aidl::android::hardware::camera::provider::ICameraProviderCallback;
using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::android::AidlMessageQueue;
using ::ndk::ScopedAStatus;

namespace {

constexpr const char *kHalPath = "/vendor/lib64/libcamera-hal.so";
constexpr const char *kDevicePrefix = "device@1.1/internal/";
constexpr size_t kMetadataQueueSize = 1 << 20;

using MetadataQueue = AidlMessageQueue<int8_t, SynchronizedReadWrite>;

ScopedAStatus fromStatus(Status s)
{
	return s == Status::OK ? ScopedAStatus::ok()
			       : ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}

ScopedAStatus fromHalError(int err)
{
	switch (err) {
	case 0:
		return ScopedAStatus::ok();
	case -EINVAL:
		return fromStatus(Status::ILLEGAL_ARGUMENT);
	case -EBUSY:
		return fromStatus(Status::CAMERA_IN_USE);
	case -EUSERS:
		return fromStatus(Status::MAX_CAMERAS_IN_USE);
	case -ENOSYS:
		return fromStatus(Status::OPERATION_NOT_SUPPORTED);
	default:
		return fromStatus(Status::INTERNAL_ERROR);
	}
}

void toAidl(const camera_metadata_t *md, CameraMetadata *out)
{
	out->metadata.clear();
	if (!md)
		return;
	const uint8_t *p = reinterpret_cast<const uint8_t *>(md);
	out->metadata.assign(p, p + get_camera_metadata_size(md));
}

void freeHandle(buffer_handle_t h)
{
	native_handle_t *nh = const_cast<native_handle_t *>(h);
	native_handle_close(nh);
	native_handle_delete(nh);
}

/* camera3 HAL fences in, AIDL fences out */
int fenceFromAidl(const NativeHandle &h)
{
	if (h.fds.empty())
		return -1;
	return dup(h.fds[0].get());
}

NativeHandle fenceToAidl(int fd)
{
	NativeHandle h;
	if (fd >= 0)
		h.fds.emplace_back(fd);	/* takes ownership */
	return h;
}

/* ---- the module ---- */

struct Module {
	camera_module_t *hal = nullptr;
	std::shared_ptr<ICameraProviderCallback> callback;
	std::mutex lock;
};
Module gModule;

std::string deviceName(int id)
{
	return kDevicePrefix + std::to_string(id);
}

int cameraId(const std::string &name)
{
	if (name.rfind(kDevicePrefix, 0) != 0)
		return -1;
	char *end;
	long id = strtol(name.c_str() + strlen(kDevicePrefix), &end, 10);
	if (*end || id < 0 || id >= gModule.hal->get_number_of_cameras())
		return -1;
	return static_cast<int>(id);
}

void deviceStatusChange(const camera_module_callbacks *, int id, int status)
{
	std::shared_ptr<ICameraProviderCallback> cb;
	{
		std::lock_guard<std::mutex> l(gModule.lock);
		cb = gModule.callback;
	}
	if (cb)
		cb->cameraDeviceStatusChange(deviceName(id), static_cast<CameraDeviceStatus>(status));
}

void torchStatusChange(const camera_module_callbacks *, const char *id, int status)
{
	std::shared_ptr<ICameraProviderCallback> cb;
	{
		std::lock_guard<std::mutex> l(gModule.lock);
		cb = gModule.callback;
	}
	if (cb)
		cb->torchModeStatusChange(deviceName(atoi(id)), static_cast<TorchModeStatus>(status));
}

const camera_module_callbacks_t gModuleCallbacks = { deviceStatusChange, torchStatusChange };

/* ---- session ---- */

class Session : public BnCameraDeviceSession, public camera3_callback_ops {
public:
	Session(camera3_device_t *dev, const std::shared_ptr<ICameraDeviceCallback> &cb,
		const camera_metadata_t *characteristics)
		: dev_(dev), callback_(cb),
		  requestQueue_(kMetadataQueueSize, false), resultQueue_(kMetadataQueueSize, false)
	{
		camera3_callback_ops::process_capture_result = sProcessCaptureResult;
		camera3_callback_ops::notify = sNotify;

		camera_metadata_ro_entry_t e;
		if (characteristics &&
		    !find_camera_metadata_ro_entry(characteristics,
						   ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, &e))
			requestKeys_.insert(e.data.i32, e.data.i32 + e.count);
	}

	~Session() override { closeDevice(); }

	int initialize() { return dev_->ops->initialize(dev_, this); }

	ScopedAStatus close() override
	{
		closeDevice();
		return ScopedAStatus::ok();
	}

	ScopedAStatus configureStreams(const StreamConfiguration &config,
				       std::vector<HalStream> *out) override;

	ScopedAStatus constructDefaultRequestSettings(RequestTemplate type,
						      CameraMetadata *out) override
	{
		std::lock_guard<std::mutex> l(lock_);
		if (!dev_)
			return fromStatus(Status::INTERNAL_ERROR);
		const camera_metadata_t *md =
			dev_->ops->construct_default_request_settings(dev_, static_cast<int>(type));
		if (!md)
			return fromStatus(Status::ILLEGAL_ARGUMENT);
		toAidl(md, out);
		return ScopedAStatus::ok();
	}

	ScopedAStatus flush() override
	{
		camera3_device_t *dev;
		{
			std::lock_guard<std::mutex> l(lock_);
			dev = dev_;
		}
		return dev ? fromHalError(dev->ops->flush(dev)) : ScopedAStatus::ok();
	}

	ScopedAStatus getCaptureRequestMetadataQueue(
		MQDescriptor<int8_t, SynchronizedReadWrite> *out) override
	{
		*out = requestQueue_.dupeDesc();
		return ScopedAStatus::ok();
	}

	ScopedAStatus getCaptureResultMetadataQueue(
		MQDescriptor<int8_t, SynchronizedReadWrite> *out) override
	{
		/* results carry their metadata inline (fmqResultSize = 0) */
		*out = resultQueue_.dupeDesc();
		return ScopedAStatus::ok();
	}

	ScopedAStatus isReconfigurationRequired(const CameraMetadata &, const CameraMetadata &,
						bool *out) override
	{
		*out = true;
		return ScopedAStatus::ok();
	}

	ScopedAStatus processCaptureRequest(const std::vector<CaptureRequest> &requests,
					    const std::vector<BufferCache> &cachesToRemove,
					    int32_t *numProcessed) override;

	ScopedAStatus signalStreamFlush(const std::vector<int32_t> &, int32_t) override
	{
		return ScopedAStatus::ok();
	}

	ScopedAStatus switchToOffline(const std::vector<int32_t> &, CameraOfflineSessionInfo *,
				      std::shared_ptr<ICameraOfflineSession> *) override
	{
		return fromStatus(Status::OPERATION_NOT_SUPPORTED);
	}

	ScopedAStatus repeatingRequestEnd(int32_t, const std::vector<int32_t> &) override
	{
		return ScopedAStatus::ok();
	}

private:
	struct BufferKey {
		int32_t streamId;
		int64_t bufferId;
		bool operator<(const BufferKey &o) const
		{
			return streamId != o.streamId ? streamId < o.streamId : bufferId < o.bufferId;
		}
	};

	struct InFlight {
		/* buffer_handle_t * given to the HAL -> AIDL buffer id */
		std::map<const buffer_handle_t *, int64_t> bufferIds;
		size_t pending;		/* output buffers not returned yet */
		bool metadataDone;
	};

	static void sProcessCaptureResult(const camera3_callback_ops *ops,
					  const camera3_capture_result_t *r)
	{
		static_cast<Session *>(const_cast<camera3_callback_ops *>(ops))->onResult(r);
	}

	static void sNotify(const camera3_callback_ops *ops, const camera3_notify_msg_t *m)
	{
		static_cast<Session *>(const_cast<camera3_callback_ops *>(ops))->onNotify(m);
	}

	void onResult(const camera3_capture_result_t *r);
	void onNotify(const camera3_notify_msg_t *m);
	int32_t streamIdOf(const camera3_stream_t *s);

	void closeDevice()
	{
		camera3_device_t *dev;
		{
			std::lock_guard<std::mutex> l(lock_);
			dev = dev_;
			dev_ = nullptr;
		}
		if (dev)
			dev->common.close(&dev->common);

		std::lock_guard<std::mutex> l(lock_);
		for (auto &b : buffers_) {
			freeHandle(b.second);
		}
		buffers_.clear();
		inFlight_.clear();
	}

	std::mutex lock_;
	camera3_device_t *dev_;
	std::shared_ptr<ICameraDeviceCallback> callback_;
	MetadataQueue requestQueue_;
	MetadataQueue resultQueue_;
	/*
	 * The HAL's copy of camera_metadata predates the framework's tags:
	 * it only gets the request keys it lists.
	 */
	std::set<int32_t> requestKeys_;
	camera_metadata_t *filterSettings(const camera_metadata_t *in) const;

	std::map<int32_t, camera3_stream_t> streams_;	/* stable addresses */
	std::map<BufferKey, buffer_handle_t> buffers_;	/* imported buffers */
	std::map<uint32_t, InFlight> inFlight_;
};

ScopedAStatus Session::configureStreams(const StreamConfiguration &config,
					std::vector<HalStream> *out)
{
	std::lock_guard<std::mutex> l(lock_);
	if (!dev_)
		return fromStatus(Status::INTERNAL_ERROR);
	if (!inFlight_.empty())
		return fromStatus(Status::INTERNAL_ERROR);

	/* keep the camera3_stream_t of streams that stay, the HAL may hold them */
	std::set<int32_t> ids;
	for (const auto &s : config.streams)
		ids.insert(s.id);
	for (auto it = streams_.begin(); it != streams_.end();) {
		if (!ids.count(it->first)) {
			/* buffers of a removed stream go with it */
			for (auto b = buffers_.begin(); b != buffers_.end();) {
				if (b->first.streamId == it->first) {
					freeHandle(b->second);
					b = buffers_.erase(b);
				} else {
					++b;
				}
			}
			it = streams_.erase(it);
		} else {
			++it;
		}
	}

	std::vector<camera3_stream_t *> list;
	for (const auto &s : config.streams) {
		auto it = streams_.find(s.id);
		if (it == streams_.end())
			it = streams_.emplace(s.id, camera3_stream_t{}).first;
		camera3_stream_t &st = it->second;

		st.stream_type = s.streamType == StreamType::INPUT ? CAMERA3_STREAM_INPUT
								     : CAMERA3_STREAM_OUTPUT;
		st.width = s.width;
		st.height = s.height;
		st.format = static_cast<int>(s.format);
		st.usage = static_cast<uint32_t>(s.usage);
		st.data_space = static_cast<android_dataspace_t>(s.dataSpace);
		st.rotation = static_cast<int>(s.rotation);
		st.physical_camera_id = nullptr;
		list.push_back(&st);
	}

	std::vector<uint8_t> sessionParams = config.sessionParams.metadata;
	camera3_stream_configuration_t cfg = {};
	cfg.num_streams = list.size();
	cfg.streams = list.data();
	cfg.operation_mode = static_cast<uint32_t>(config.operationMode);
	cfg.session_parameters = sessionParams.empty()
		? nullptr
		: reinterpret_cast<const camera_metadata_t *>(sessionParams.data());

	int ret = dev_->ops->configure_streams(dev_, &cfg);
	if (ret) {
		ALOGE("configure_streams: %d", ret);
		return fromHalError(ret);
	}

	out->clear();
	for (const auto &s : config.streams) {
		const camera3_stream_t &st = streams_[s.id];
		HalStream h;
		h.id = s.id;
		h.overrideFormat =
			static_cast<::aidl::android::hardware::graphics::common::PixelFormat>(st.format);
		h.overrideDataSpace =
			static_cast<::aidl::android::hardware::graphics::common::Dataspace>(st.data_space);
		if (st.stream_type == CAMERA3_STREAM_OUTPUT) {
			h.producerUsage = static_cast<::aidl::android::hardware::graphics::common::BufferUsage>(st.usage);
			h.consumerUsage = static_cast<::aidl::android::hardware::graphics::common::BufferUsage>(0);
		} else {
			h.producerUsage = static_cast<::aidl::android::hardware::graphics::common::BufferUsage>(0);
			h.consumerUsage = static_cast<::aidl::android::hardware::graphics::common::BufferUsage>(st.usage);
		}
		h.maxBuffers = st.max_buffers;
		h.supportOffline = false;
		out->push_back(h);
	}
	return ScopedAStatus::ok();
}

ScopedAStatus Session::processCaptureRequest(const std::vector<CaptureRequest> &requests,
					     const std::vector<BufferCache> &cachesToRemove,
					     int32_t *numProcessed)
{
	*numProcessed = 0;
	std::unique_lock<std::mutex> l(lock_);
	if (!dev_)
		return fromStatus(Status::INTERNAL_ERROR);

	for (const auto &c : cachesToRemove) {
		auto it = buffers_.find({ c.streamId, c.bufferId });
		if (it != buffers_.end()) {
			freeHandle(it->second);
			buffers_.erase(it);
		}
	}

	for (const auto &req : requests) {
		std::vector<int8_t> settings;
		if (req.fmqSettingsSize > 0) {
			settings.resize(req.fmqSettingsSize);
			if (!requestQueue_.read(settings.data(), req.fmqSettingsSize)) {
				ALOGE("frame %d: settings not in the queue", req.frameNumber);
				return fromStatus(Status::ILLEGAL_ARGUMENT);
			}
		} else if (!req.settings.metadata.empty()) {
			settings.assign(req.settings.metadata.begin(), req.settings.metadata.end());
		}

		std::unique_ptr<camera_metadata_t, void (*)(camera_metadata_t *)> filtered(
			nullptr, free_camera_metadata);
		if (!settings.empty()) {
			auto *md = reinterpret_cast<const camera_metadata_t *>(settings.data());
			if (validate_camera_metadata_structure(md, nullptr)) {
				ALOGE("frame %d: invalid settings", req.frameNumber);
				return fromStatus(Status::ILLEGAL_ARGUMENT);
			}
			filtered.reset(filterSettings(md));
		}

		camera3_capture_request_t hr = {};
		hr.frame_number = req.frameNumber;
		hr.settings = filtered.get();
		hr.input_buffer = nullptr;

		InFlight inflight{ {}, req.outputBuffers.size(), false };
		std::vector<camera3_stream_buffer_t> outs;
		for (const auto &b : req.outputBuffers) {
			auto st = streams_.find(b.streamId);
			if (st == streams_.end())
				return fromStatus(Status::ILLEGAL_ARGUMENT);

			BufferKey key{ b.streamId, b.bufferId };
			auto it = buffers_.find(key);
			if (it == buffers_.end()) {
				if (b.buffer.fds.empty()) {
					ALOGE("frame %d: unknown buffer %" PRId64, req.frameNumber, b.bufferId);
					return fromStatus(Status::ILLEGAL_ARGUMENT);
				}
				it = buffers_.emplace(key, ::android::dupFromAidl(b.buffer)).first;
			}

			camera3_stream_buffer_t sb = {};
			sb.stream = &st->second;
			sb.buffer = &it->second;
			sb.status = CAMERA3_BUFFER_STATUS_OK;
			sb.acquire_fence = fenceFromAidl(b.acquireFence);
			sb.release_fence = -1;
			outs.push_back(sb);
			inflight.bufferIds[sb.buffer] = b.bufferId;
		}
		hr.num_output_buffers = outs.size();
		hr.output_buffers = outs.data();

		inFlight_[req.frameNumber] = std::move(inflight);

		/* results may come back from the HAL before this returns */
		l.unlock();
		int ret = dev_->ops->process_capture_request(dev_, &hr);
		l.lock();
		if (ret) {
			ALOGE("process_capture_request %d: %d", req.frameNumber, ret);
			inFlight_.erase(req.frameNumber);
			return fromHalError(ret);
		}
		(*numProcessed)++;
	}
	return ScopedAStatus::ok();
}

camera_metadata_t *Session::filterSettings(const camera_metadata_t *in) const
{
	const size_t n = get_camera_metadata_entry_count(in);
	camera_metadata_t *out =
		allocate_camera_metadata(n, get_camera_metadata_data_count(in));
	for (size_t i = 0; i < n; i++) {
		camera_metadata_ro_entry_t e;
		if (get_camera_metadata_ro_entry(in, i, &e))
			continue;
		if (!requestKeys_.empty() && !requestKeys_.count(e.tag))
			continue;
		add_camera_metadata_entry(out, e.tag, e.data.u8, e.count);
	}
	return out;
}

int32_t Session::streamIdOf(const camera3_stream_t *s)
{
	for (const auto &st : streams_)
		if (&st.second == s)
			return st.first;
	return -1;
}

void Session::onResult(const camera3_capture_result_t *r)
{
	CaptureResult res;
	res.frameNumber = r->frame_number;
	res.fmqResultSize = 0;
	res.partialResult = r->partial_result;
	toAidl(r->result, &res.result);
	res.inputBuffer.streamId = -1;

	{
		std::lock_guard<std::mutex> l(lock_);
		auto it = inFlight_.find(r->frame_number);
		for (uint32_t i = 0; i < r->num_output_buffers; i++) {
			const camera3_stream_buffer_t &b = r->output_buffers[i];
			StreamBuffer sb;
			sb.streamId = streamIdOf(b.stream);
			sb.bufferId = 0;
			if (it != inFlight_.end()) {
				auto id = it->second.bufferIds.find(b.buffer);
				if (id != it->second.bufferIds.end())
					sb.bufferId = id->second;
				if (it->second.pending)
					it->second.pending--;
			}
			sb.status = b.status == CAMERA3_BUFFER_STATUS_OK ? BufferStatus::OK
									 : BufferStatus::ERROR;
			if (b.acquire_fence >= 0)
				::close(b.acquire_fence);
			sb.releaseFence = fenceToAidl(b.release_fence);
			res.outputBuffers.push_back(std::move(sb));
		}
		if (it != inFlight_.end()) {
			if (r->result && r->partial_result >= 1)
				it->second.metadataDone = true;
			if (!it->second.pending && it->second.metadataDone)
				inFlight_.erase(it);
		}
	}

	std::vector<CaptureResult> results;
	results.push_back(std::move(res));
	callback_->processCaptureResult(results);
}

void Session::onNotify(const camera3_notify_msg_t *m)
{
	NotifyMsg msg;
	if (m->type == CAMERA3_MSG_SHUTTER) {
		ShutterMsg s;
		s.frameNumber = m->message.shutter.frame_number;
		s.timestamp = m->message.shutter.timestamp;
		s.readoutTimestamp = m->message.shutter.timestamp;
		msg.set<NotifyMsg::shutter>(s);
	} else if (m->type == CAMERA3_MSG_ERROR) {
		ErrorMsg e;
		e.frameNumber = m->message.error.frame_number;
		{
			std::lock_guard<std::mutex> l(lock_);
			e.errorStreamId = m->message.error.error_stream
				? streamIdOf(m->message.error.error_stream) : -1;
			/* a failed request returns no more metadata */
			if (m->message.error.error_code == CAMERA3_MSG_ERROR_REQUEST ||
			    m->message.error.error_code == CAMERA3_MSG_ERROR_RESULT) {
				auto it = inFlight_.find(e.frameNumber);
				if (it != inFlight_.end()) {
					it->second.metadataDone = true;
					if (!it->second.pending)
						inFlight_.erase(it);
				}
			}
		}
		e.errorCode = static_cast<ErrorCode>(m->message.error.error_code);
		msg.set<NotifyMsg::error>(e);
	} else {
		return;
	}
	std::vector<NotifyMsg> msgs;
	msgs.push_back(msg);
	callback_->notify(msgs);
}

/* ---- device ---- */

class Device : public BnCameraDevice {
public:
	explicit Device(int id) : id_(id) {}

	ScopedAStatus getCameraCharacteristics(CameraMetadata *out) override
	{
		camera_info info = {};
		int ret = gModule.hal->get_camera_info(id_, &info);
		if (ret)
			return fromHalError(ret);
		toAidl(info.static_camera_characteristics, out);
		return ScopedAStatus::ok();
	}

	ScopedAStatus getPhysicalCameraCharacteristics(const std::string &, CameraMetadata *) override
	{
		return fromStatus(Status::ILLEGAL_ARGUMENT);
	}

	ScopedAStatus getResourceCost(CameraResourceCost *out) override
	{
		camera_info info = {};
		int ret = gModule.hal->get_camera_info(id_, &info);
		if (ret)
			return fromHalError(ret);
		out->resourceCost = info.resource_cost;
		out->conflictingDevices.clear();
		for (size_t i = 0; i < info.conflicting_devices_length; i++)
			out->conflictingDevices.push_back(deviceName(atoi(info.conflicting_devices[i])));
		return ScopedAStatus::ok();
	}

	ScopedAStatus isStreamCombinationSupported(const StreamConfiguration &, bool *out) override
	{
		/* the HAL validates the combination when it is configured */
		*out = true;
		return ScopedAStatus::ok();
	}

	ScopedAStatus open(const std::shared_ptr<ICameraDeviceCallback> &cb,
			   std::shared_ptr<ICameraDeviceSession> *out) override
	{
		std::string name = std::to_string(id_);
		hw_device_t *hw = nullptr;
		int ret = gModule.hal->common.methods->open(&gModule.hal->common, name.c_str(), &hw);
		if (ret || !hw) {
			ALOGE("open camera %d: %d", id_, ret);
			return fromHalError(ret ? ret : -ENODEV);
		}
		camera_info info = {};
		gModule.hal->get_camera_info(id_, &info);
		auto session = ndk::SharedRefBase::make<Session>(
			reinterpret_cast<camera3_device_t *>(hw), cb,
			info.static_camera_characteristics);
		ret = session->initialize();
		if (ret) {
			ALOGE("initialize camera %d: %d", id_, ret);
			session->close();
			return fromHalError(ret);
		}
		*out = session;
		return ScopedAStatus::ok();
	}

	ScopedAStatus openInjectionSession(const std::shared_ptr<ICameraDeviceCallback> &,
					   std::shared_ptr<ICameraInjectionSession> *) override
	{
		return fromStatus(Status::OPERATION_NOT_SUPPORTED);
	}

	ScopedAStatus setTorchMode(bool) override
	{
		return fromStatus(Status::OPERATION_NOT_SUPPORTED);
	}

	ScopedAStatus turnOnTorchWithStrengthLevel(int32_t) override
	{
		return fromStatus(Status::OPERATION_NOT_SUPPORTED);
	}

	ScopedAStatus getTorchStrengthLevel(int32_t *) override
	{
		return fromStatus(Status::OPERATION_NOT_SUPPORTED);
	}

private:
	int id_;
};

/* ---- provider ---- */

class Provider : public BnCameraProvider {
public:
	ScopedAStatus setCallback(const std::shared_ptr<ICameraProviderCallback> &cb) override
	{
		std::lock_guard<std::mutex> l(gModule.lock);
		gModule.callback = cb;
		return ScopedAStatus::ok();
	}

	ScopedAStatus getVendorTags(std::vector<VendorTagSection> *out) override
	{
		out->clear();
		return ScopedAStatus::ok();
	}

	ScopedAStatus getCameraIdList(std::vector<std::string> *out) override
	{
		out->clear();
		for (int i = 0; i < gModule.hal->get_number_of_cameras(); i++)
			out->push_back(deviceName(i));
		return ScopedAStatus::ok();
	}

	ScopedAStatus getCameraDeviceInterface(const std::string &name,
					       std::shared_ptr<ICameraDevice> *out) override
	{
		int id = cameraId(name);
		if (id < 0)
			return fromStatus(Status::ILLEGAL_ARGUMENT);
		*out = ndk::SharedRefBase::make<Device>(id);
		return ScopedAStatus::ok();
	}

	ScopedAStatus notifyDeviceStateChange(int64_t) override
	{
		return ScopedAStatus::ok();
	}

	ScopedAStatus getConcurrentCameraIds(std::vector<ConcurrentCameraIdCombination> *out) override
	{
		out->clear();
		return ScopedAStatus::ok();
	}

	ScopedAStatus isConcurrentStreamCombinationSupported(
		const std::vector<CameraIdAndStreamCombination> &, bool *out) override
	{
		*out = false;
		return ScopedAStatus::ok();
	}
};

} /* namespace */

int main()
{
	ABinderProcess_setThreadPoolMaxThreadCount(6);

	/* the S8's rear sensor is mounted the other way round */
	if (android::base::StartsWith(android::base::GetProperty("ro.boot.bootloader", ""), "G950"))
		setenv("LIBCAMERA_HAL_CONFIG", "/vendor/etc/libcamera/camera_hal_dreamlte.yaml", 1);

	void *lib = dlopen(kHalPath, RTLD_NOW);
	if (!lib) {
		ALOGE("dlopen %s: %s", kHalPath, dlerror());
		return 1;
	}
	gModule.hal = static_cast<camera_module_t *>(dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR));
	if (!gModule.hal) {
		ALOGE("%s has no camera module", kHalPath);
		return 1;
	}
	if (gModule.hal->init && gModule.hal->init()) {
		ALOGE("camera module init failed");
		return 1;
	}
	gModule.hal->set_callbacks(&gModuleCallbacks);
	ALOGI("%s: %d cameras", gModule.hal->common.name, gModule.hal->get_number_of_cameras());

	auto provider = ndk::SharedRefBase::make<Provider>();
	const std::string instance = std::string(Provider::descriptor) + "/internal/0";
	if (AServiceManager_addService(provider->asBinder().get(), instance.c_str()) != STATUS_OK) {
		ALOGE("could not register %s", instance.c_str());
		return 1;
	}
	ABinderProcess_joinThreadPool();
	return 1;
}
