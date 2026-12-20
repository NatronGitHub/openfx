
// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFX_MEMORY_H
#define OFX_MEMORY_H

#include <memory>
#include <cstddef> // size_t

#include "ofxImageEffect.h" // OfxImageMemoryHandle
#include "ofxhPropertySuite.h" // OFX_HOSTSUPPORT_NO_SANITIZE_VPTR

namespace OFX {

  namespace Host {
    /// std::unique_ptr, under the name the hosts use (std::auto_ptr was removed in C++17)
    template <typename T>
    using auto_ptr = std::unique_ptr<T>;

    namespace Memory {

      class Instance {
        static constexpr int kMagic = 0x0f3e3017; ///< magic number for image memory
        const int _magic = kMagic; ///< to tell a memory handle from another pointer (first: the smallest offset)

      public:
        Instance();

        virtual ~Instance();        
        virtual bool alloc(size_t nBytes);
        virtual OfxImageMemoryHandle getHandle();
        virtual bool freeMem(); // returns true if object can be deleted
        virtual void* getPtr();
        virtual void lock();
        virtual void unlock();

        /// is this image memory, or another pointer that a plug-in passed as a memory handle?
        /// ("kOfxStatErrBadHandle if the value of memoryHandle was not a valid pointer returned by
        /// OfxImageEffectSuiteV1::imageMemoryAlloc", ofxImageEffect.h). Not virtual: it is called on
        /// that pointer, before anything is known of it, as Property::Set::verifyMagic()
        /// (OFX_HOSTSUPPORT_NO_SANITIZE_VPTR, ofxhPropertySuite.h). Freed memory isn't detected.
        OFX_HOSTSUPPORT_NO_SANITIZE_VPTR bool verifyMagic() const { return _magic == kMagic; }

      protected:
        char*   _ptr;
        int     _locked;

      private:
        // not copyable: the instance owns _ptr, which freeMem() and the destructor delete[], so
        // that a copy would free it twice (C.21, C.67)
        Instance(const Instance &) = delete;
        Instance &operator=(const Instance &) = delete;
      };

      /// the image memory of a handle that a plug-in passed (an OfxImageMemoryHandle,
      /// Instance::getHandle()), or NULL if the handle is NULL or not image memory (its magic
      /// number): the suite functions then return kOfxStatErrBadHandle. As
      /// ImageEffect::effectBaseFromHandle().
      OFX_HOSTSUPPORT_NO_SANITIZE_VPTR
      inline Instance *memoryFromHandle(OfxImageMemoryHandle handle)
      {
        Instance *memory = reinterpret_cast<Instance *>(handle);
        return memory && memory->verifyMagic() ? memory : NULL;
      }

    } // Memory

  } // Host

} // OFX

#endif // OFX_MEMORY_H
