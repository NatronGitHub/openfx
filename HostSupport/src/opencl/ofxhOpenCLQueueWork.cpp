// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhOpenCLQueueWork.h: the work on a Queue.

#include "ofxhOpenCLQueueWork.h"

#include <algorithm>
#include <iterator>

namespace OFX {
  namespace Host {
    namespace OpenCL {
      namespace Detail {

        void QueueWork::end(bool waited)
        {
          const std::vector<Idle> idle = endWork(waited);
          _queue = nullptr;
          for (const Idle &i : idle) {
            free(i.first, i.second);
          }
          // (the events left, after a wait that failed, are leaked: releasing them would need the
          // driver that just failed)
        }

        void QueueWork::leak() noexcept
        {
          try {
            endWork(false);
          } catch (...) {
            // (the host's logger threw, after the leak; C.36)
          }
          _queue = nullptr;
        }

        void QueueWork::addEvent(cl_event event)
        {
          std::lock_guard<std::mutex> lock(_eventsMutex);
          _events.push_back(event);
        }

        void QueueWork::free(const GPU::PoolKey &key, void *mem)
        {
          if (keepIdle(key, mem)) {
            return;
          }
          if (unfinished()) {
            _device._pool->releaseQuietly(mem);
          } else {
            giveIdle(key, mem);
          }
        }

        std::size_t QueueWork::clearIdle()
        {
          const std::vector<Idle> idle = takeAllIdle();
          for (const Idle &i : idle) {
            _device._pool->releaseQuietly(i.second);
          }
          return idle.size();
        }

        void QueueWork::giveIdle(const GPU::PoolKey &key, void *mem)
        {
          _device._pool->give(key, mem);
        }

        void QueueWork::log(LogLevel level, const std::string &message) const
        {
          _device.log(level, "OpenCL: " + message);
        }

        bool QueueWork::waitForDevice(std::string &error)
        {
          cl_command_queue queue = _queue;
          if (!queue) {
            return true;
          }
          const CLFunctions &cl = _device.cl();
          std::vector<cl_event> events;
          {
            std::lock_guard<std::mutex> lock(_eventsMutex);
            events.swap(_events);
          }
          cl_int err = kCLSuccess;
          const auto putBack = [&] {
            std::lock_guard<std::mutex> lock(_eventsMutex);
            std::copy_if(events.begin(), events.end(), std::back_inserter(_events), [](cl_event e) { return e != nullptr; });
          };
          try {
            _device.driverCall([&] {
              err = cl.Finish(queue);
              if (err != kCLSuccess) {
                error = "clFinish: " + errorName(err);
                return;
              }
              for (cl_event &e : events) {
                cl_int status = kCLSuccess;
                const cl_int got = cl.GetEventInfo(e, kCLEventCommandExecutionStatus, sizeof status, &status, nullptr);
                if (error.empty() && (got != kCLSuccess || status < 0)) {
                  error = got != kCLSuccess ? "clGetEventInfo: " + errorName(got) : "an upload or a copy failed: " + errorName(status);
                }
                cl.ReleaseEvent(e);
                e = nullptr;
              }
            });
            if (err != kCLSuccess) {
              _device.checkUsable();
            }
          } catch (...) {
            // (Hooks::driverCall or the host's logger threw: the error isn't lost, for the next wait)
            putBack();
            if (!error.empty()) {
              failed(error);
            }
            throw;
          }
          putBack();  // (none if clFinish worked)
          return err == kCLSuccess;
        }

      } // Detail
    } // OpenCL
  } // Host
} // OFX
