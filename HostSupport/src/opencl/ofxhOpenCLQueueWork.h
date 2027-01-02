#ifndef OFXH_OPENCL_QUEUE_WORK_H
#define OFXH_OPENCL_QUEUE_WORK_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to openfx::HostSupportOpenCL, not installed: the work on a Queue
// (../gpu/ofxhGPUQueueWork.h), with the events of its commands.

#include "ofxhOpenCLDevice.h"
#include "ofxhOpenCLFunctions.h"
#include "../gpu/ofxhGPUQueueWork.h"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

namespace OFX {
  namespace Host {
    namespace OpenCL {
      namespace Detail {

        /// The work of a Queue. Its idle resources are buffers and Images of the Device's pool,
        /// where they go back after a wait
        class QueueWork : public GPU::QueueWork {
        public:
          QueueWork(Device &device, void *queue) : _device(device), _queue(static_cast<cl_command_queue>(queue)) {}

          Device &device() const { return _device; }
          GPU::HostStaging &staging() const { return *_device._staging; }

          /// ~Queue, after its last wait, which succeeded if waited: the queue is given back
          void end(bool waited);
          /// the same when the wait or end() threw: nothing is released
          void leak() noexcept;

          /// The event of a command that doesn't block (a write, a fill, a copy), which this
          /// releases: clFinish doesn't report a command that failed, its event does
          /// ("CL_EVENT_COMMAND_EXECUTION_STATUS ... Error code given by a negative integer value",
          /// clGetEventInfo). Any thread may add one (inputs fetched from the multi-thread suite)
          void addEvent(cl_event event);

          /// Gives back a buffer or an Image that earlier work on the queue may use, on any thread:
          /// idle for the next session on the queue, or, after its end, to the Device's pool, or
          /// released if the last wait failed (OpenCL keeps it alive while its commands run)
          void free(const GPU::PoolKey &key, void *mem);
          /// releases the idle ones, for a caller short of device memory; how many there were
          std::size_t clearIdle();

        private:
          /// clFinish, then the commands' events
          bool waitForDevice(std::string &error) override;
          void giveIdle(const GPU::PoolKey &key, void *mem) override;
          void log(LogLevel level, const std::string &message) const override;

          Device &_device;
          std::mutex _eventsMutex;
          std::vector<cl_event> _events;
          std::atomic<cl_command_queue> _queue;  ///< null once it ended: another Queue may have it
        };

      } // Detail
    } // OpenCL
  } // Host
} // OFX

#endif // OFXH_OPENCL_QUEUE_WORK_H
