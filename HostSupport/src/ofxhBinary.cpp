// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#include "ofxhBinary.h"
#include "ofxhUtilities.h"

using namespace OFX;

Binary::Binary(const std::string &binaryPath): _binaryPath(binaryPath), _invalid(false), _dlHandle(NULL), _users(0)
{
  _invalid = !getFileModTimeAndSize(binaryPath, _time, _size);
}

bool Binary::getFileModTimeAndSize(const std::string &binaryPath, time_t& modificationTime, off_t& fileSize)
{
  int statRet;
#ifdef WINDOWS
  struct _stat64 sb;
  std::wstring widePath = OFX::utf8_to_utf16(binaryPath);
  statRet = _wstat64(widePath.c_str(), &sb);
#else
  struct stat sb;
  statRet = stat(binaryPath.c_str(), &sb);
#endif
  if (statRet != 0) {
    modificationTime = 0;
    fileSize = 0;
    return false;
  } else {
    modificationTime = sb.st_mtime;
    fileSize = sb.st_size;
    return true;
  }
}

// actually open the binary.
void Binary::load() 
{
  if(_invalid)
    return;

#if defined (UNIX)
  _dlHandle = dlopen(_binaryPath.c_str(), RTLD_LAZY|RTLD_LOCAL);
#else
  _dlHandle = LoadLibraryW(utf8_to_utf16(_binaryPath).c_str());
#endif
  if (_dlHandle == 0) {
#if defined (UNIX)
    const char *why = dlerror();
    OFX::Host::logMessage(OFX::Host::LogLevel::Error, "couldn't open library " + _binaryPath + " because " + (why ? why : "(no dlerror)"));
#else
    LPVOID lpMsgBuf = NULL;
    DWORD err = GetLastError();

    // explicitly use the ANSI version of FOrmatMessage to get a char*
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER |
      FORMAT_MESSAGE_FROM_SYSTEM |
      FORMAT_MESSAGE_IGNORE_INSERTS,
      NULL,
      err,
      MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      (LPSTR) &lpMsgBuf,
      0, NULL);

    OFX::Host::logMessage(OFX::Host::LogLevel::Error, "couldn't open library " + _binaryPath + " because " +
                          (lpMsgBuf ? (const char *)lpMsgBuf : "(no message)") + " was returned");
    if (lpMsgBuf != NULL) {
      LocalFree(lpMsgBuf);
    }
#endif
    _invalid = true;
  }
}

/// close the binary
void Binary::unload() {
  if (_dlHandle != 0) {
#if defined (UNIX)
    dlclose(_dlHandle);
#elif defined (WINDOWS)
    FreeLibrary(_dlHandle);
#endif
    _dlHandle = 0;
  }
}

/// look up a symbol in the binary file and return it as a pointer.
/// returns null pointer if not found, or if the library is not loaded.
void *Binary::findSymbol(const std::string &symbol) {
  if (_dlHandle != 0) {
#if defined(UNIX)
    return dlsym(_dlHandle, symbol.c_str());
#elif defined (WINDOWS)
    return (void*)GetProcAddress(_dlHandle, symbol.c_str());
#endif
  } else {
    return 0;
  }
}


void Binary::ref()
{
  if (_users == 0) {
    load();
  }
  _users++;
}

void Binary::unref()
{
  _users--;
  if (_users == 0) {
    unload();
  }
  if (_users < 0) {
    _users = 0;
  }
}


