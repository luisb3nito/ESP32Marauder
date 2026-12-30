// FileTransferCLI.h
//
// "Marauder File Manager" addition to the official ESP32Marauder firmware.
//
// IMPORTANT (v2 of this patch): the official repo already includes an
// "sdstream" command (see SdStreamProtocol.h / CommandLine.cpp) that covers
// file DOWNLOAD with a base64 + CRC32 framed protocol, under the
// "@MARAUDER:" prefix. So this patch does NOT reimplement downloading:
// it only adds what was actually missing -
//   - lsjson <path>   JSON directory listing (reuses the existing
//                     sd_obj.listDirectory())
//   - rmfile <path>   delete a file (reuses the existing
//                     sd_obj.removeFile())
//   - mkdirf <path>   create a folder (SD.mkdir, no command for this existed)
//   - sdwrite <path> <size> <crc32hex>
//                     UPLOAD a file to the SD card. This is the reverse
//                     counterpart of "sdstream" and follows the exact same
//                     framed protocol style, including the CRC32 from
//                     SdStreamProtocol.h, to avoid duplicating code.
//
// Everything lives under #ifdef HAS_SD, same as the rest of the project's
// SD-related code.

#ifndef FileTransferCLI_h
#define FileTransferCLI_h

#include <Arduino.h>
#include <LinkedList.h>

class FileTransferCLI {
  public:
    // Dispatches one of the new commands if cmd matches, and returns true.
    // If cmd isn't one of ours, returns false and the original CommandLine
    // keeps going through its if/else chain as if we were never here.
    bool handleCommand(const String& cmd, LinkedList<String>* cmd_args);

  private:
    void cmdLsJson(const String& path);
    void cmdRmFile(const String& path);
    void cmdMkdir(const String& path);
    void cmdSdWrite(const String& path, size_t expectedSize, const String& expectedCrcHex);
};

extern FileTransferCLI file_transfer_obj;

#endif
