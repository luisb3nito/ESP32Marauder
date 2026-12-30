// FileTransferCLI.cpp
//
// See FileTransferCLI.h for the reasoning behind this design: it reuses as
// much as possible of what the official repo already provides
// (SdStreamProtocol.h for the CRC32, the same "@MARAUDER:" framing used by
// "sdstream", and SDInterface's existing methods) instead of reimplementing
// anything.

#include "FileTransferCLI.h"
#include "CommandLine.h"        // declares: extern SDInterface sd_obj; extern WiFiScan wifi_scan_obj;
#include "SdStreamProtocol.h"   // marauder::sdStreamCrc32Update/Finish, kSdStreamChunkSize, etc.
#include "mbedtls/base64.h"

FileTransferCLI file_transfer_obj;

// ---------------------------------------------------------------------------
// lsjson <path>  — JSON directory listing.
// Reuses sd_obj.listDirectory(), which the device's own delete browser
// (SDInterface.cpp) already uses — the filesystem walk is not reimplemented.
// ---------------------------------------------------------------------------
void FileTransferCLI::cmdLsJson(const String& path) {
#ifdef HAS_SD
  if (!sd_obj.supported) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"lsjson\",\"status\":\"error\",\"code\":\"SD_NOT_READY\"}"));
    return;
  }

  LinkedList<SDDirectoryEntry> entries;
  String target = path.length() == 0 ? "/" : path;
  if (!sd_obj.listDirectory(target, &entries)) {
    Serial.printf(
      "@MARAUDER:{\"protocol\":1,\"command\":\"lsjson\",\"status\":\"error\",\"code\":\"NOT_FOUND\",\"path\":\"%s\"}\n",
      target.c_str()
    );
    return;
  }

  String json = "@MARAUDER:{\"protocol\":1,\"command\":\"lsjson\",\"status\":\"success\",\"path\":\"" +
                target + "\",\"entries\":[";
  for (int i = 0; i < entries.size(); i++) {
    SDDirectoryEntry e = entries.get(i);
    if (i > 0) json += ",";
    json += "{\"name\":\"" + e.name + "\",\"dir\":" +
            (e.is_directory ? "true" : "false") + "}";
  }
  json += "]}";
  Serial.println(json);
#else
  Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"lsjson\",\"status\":\"error\",\"code\":\"SD_NOT_SUPPORTED\"}"));
#endif
}

// ---------------------------------------------------------------------------
// rmfile <path> — reuses the existing sd_obj.removeFile() (already used by
// the on-screen delete browser).
// ---------------------------------------------------------------------------
void FileTransferCLI::cmdRmFile(const String& path) {
#ifdef HAS_SD
  if (!sd_obj.supported) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"rmfile\",\"status\":\"error\",\"code\":\"SD_NOT_READY\"}"));
    return;
  }
  if (sd_obj.removeFile(path)) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"rmfile\",\"status\":\"success\"}"));
  } else {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"rmfile\",\"status\":\"error\",\"code\":\"FAILED\"}"));
  }
#else
  Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"rmfile\",\"status\":\"error\",\"code\":\"SD_NOT_SUPPORTED\"}"));
#endif
}

// ---------------------------------------------------------------------------
// mkdirf <path> — there was no way to create folders before; this is the
// only piece here that doesn't reuse an SDInterface method, because
// SDInterface doesn't expose one. Uses SD.mkdir() directly (the same
// <SD.h> library that SDInterface.cpp already uses internally).
// ---------------------------------------------------------------------------
void FileTransferCLI::cmdMkdir(const String& path) {
#ifdef HAS_SD
  if (!sd_obj.supported) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"mkdirf\",\"status\":\"error\",\"code\":\"SD_NOT_READY\"}"));
    return;
  }
  if (SD.exists(path)) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"mkdirf\",\"status\":\"error\",\"code\":\"EXISTS\"}"));
    return;
  }
  if (SD.mkdir(path)) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"mkdirf\",\"status\":\"success\"}"));
  } else {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"mkdirf\",\"status\":\"error\",\"code\":\"FAILED\"}"));
  }
#else
  Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"mkdirf\",\"status\":\"error\",\"code\":\"SD_NOT_SUPPORTED\"}"));
#endif
}

// ---------------------------------------------------------------------------
// sdwrite <path> <size> <crc32hex> — UPLOAD a file. This is the reverse
// counterpart of "sdstream": same "@MARAUDER:" framing, same CRC32 from
// SdStreamProtocol.h, same chunk size (kSdStreamChunkSize).
//
// Protocol:
//   PC  -> sdwrite /path/file.bin 48213 3a7f2c91
//   ESP -> @MARAUDER:{"protocol":1,"command":"sdwrite","status":"ready"}
//   PC  -> @MARAUDER:DATA:<base64 chunk 1>
//   PC  -> @MARAUDER:DATA:<base64 chunk 2>
//   ...
//   PC  -> @MARAUDER:END
//   ESP -> @MARAUDER:{"protocol":1,"command":"sdwrite","status":"success","bytes":48213,"crc32":"3a7f2c91"}
// ---------------------------------------------------------------------------
void FileTransferCLI::cmdSdWrite(const String& path, size_t expectedSize, const String& expectedCrcHex) {
#ifdef HAS_SD
  if (wifi_scan_obj.scanning()) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"BUSY\"}"));
    return;
  }
  if (!sd_obj.supported) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"SD_NOT_READY\"}"));
    return;
  }
  if (path.length() == 0) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"PATH_REQUIRED\"}"));
    return;
  }

  if (SD.exists(path)) SD.remove(path); // overwrite cleanly
  File out = SD.open(path, FILE_WRITE);
  if (!out) {
    Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"CANT_CREATE\"}"));
    return;
  }

  Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"ready\"}"));

  uint32_t crc = marauder::kSdStreamCrc32Initial;
  size_t total = 0;
  bool success = true;
  String error_code = "";

  uint8_t decoded[marauder::kSdStreamChunkSize + 3]; // margin for base64 rounding
  unsigned long last_line_at = millis();
  const unsigned long TIMEOUT_MS = 15000;

  while (true) {
    if (!Serial.available()) {
      if (millis() - last_line_at > TIMEOUT_MS) {
        success = false;
        error_code = "TIMEOUT";
        break;
      }
      delay(0);
      continue;
    }
    last_line_at = millis();

    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;

    if (line == "@MARAUDER:END") {
      break;
    }

    if (!line.startsWith("@MARAUDER:DATA:")) {
      continue; // ignore any line that isn't part of this protocol
    }

    String b64 = line.substring(strlen("@MARAUDER:DATA:"));
    size_t decoded_len = 0;
    int result = mbedtls_base64_decode(
      decoded, sizeof(decoded), &decoded_len,
      (const unsigned char*)b64.c_str(), b64.length()
    );
    if (result != 0) {
      success = false;
      error_code = "DECODE_FAILED";
      break;
    }

    out.write(decoded, decoded_len);
    crc = marauder::sdStreamCrc32Update(crc, decoded, decoded_len);
    total += decoded_len;

    if (total > expectedSize + marauder::kSdStreamChunkSize) {
      success = false;
      error_code = "SIZE_MISMATCH";
      break;
    }
  }

  out.close();
  crc = marauder::sdStreamCrc32Finish(crc);

  if (!success) {
    SD.remove(path);
    Serial.printf(
      "@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"%s\",\"bytes\":%u}\n",
      error_code.c_str(), static_cast<unsigned int>(total)
    );
    return;
  }

  if (total != expectedSize) {
    SD.remove(path);
    Serial.printf(
      "@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"SIZE_MISMATCH\",\"bytes\":%u}\n",
      static_cast<unsigned int>(total)
    );
    return;
  }

  char crc_hex[9];
  snprintf(crc_hex, sizeof(crc_hex), "%08x", crc);
  if (!expectedCrcHex.equalsIgnoreCase(String(crc_hex))) {
    SD.remove(path);
    Serial.printf(
      "@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"CRC_MISMATCH\",\"bytes\":%u}\n",
      static_cast<unsigned int>(total)
    );
    return;
  }

  Serial.printf(
    "@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"success\",\"bytes\":%u,\"crc32\":\"%s\"}\n",
    static_cast<unsigned int>(total), crc_hex
  );
#else
  Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"SD_NOT_SUPPORTED\"}"));
#endif
}

// ---------------------------------------------------------------------------
// Single entry point (see INTEGRATION.md for the hook: 1 include + 1 call
// in runCommand(), nothing else is touched in CommandLine.cpp).
// ---------------------------------------------------------------------------
bool FileTransferCLI::handleCommand(const String& cmd, LinkedList<String>* cmd_args) {
  if (cmd == "lsjson") {
    cmdLsJson(cmd_args->size() > 1 ? cmd_args->get(1) : "/");
    return true;
  }
  if (cmd == "rmfile") {
    if (cmd_args->size() < 2) {
      Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"rmfile\",\"status\":\"error\",\"code\":\"PATH_REQUIRED\"}"));
      return true;
    }
    cmdRmFile(cmd_args->get(1));
    return true;
  }
  if (cmd == "mkdirf") {
    if (cmd_args->size() < 2) {
      Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"mkdirf\",\"status\":\"error\",\"code\":\"PATH_REQUIRED\"}"));
      return true;
    }
    cmdMkdir(cmd_args->get(1));
    return true;
  }
  if (cmd == "sdwrite") {
    if (cmd_args->size() < 4) {
      Serial.println(F("@MARAUDER:{\"protocol\":1,\"command\":\"sdwrite\",\"status\":\"error\",\"code\":\"PATH_REQUIRED\"}"));
      return true;
    }
    cmdSdWrite(cmd_args->get(1), (size_t)cmd_args->get(2).toInt(), cmd_args->get(3));
    return true;
  }
  return false; // not one of ours, let the original CLI continue
}
