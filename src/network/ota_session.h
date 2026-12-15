#pragma once
// Resumable firmware upload (since 0.8.1). A 2.6 MB image in one HTTP request broke
// off with "Broken pipe" in 2 of 6 uploads (25.11.2026). Now an update is a session:
//
//   POST /api/ota/begin   {"size":N,"sha256":"<hex>"}   -> {"offset":0,...}
//                         (same size+sha while a session runs: resume, returns its offset)
//   POST /api/ota/chunk?offset=N   raw body, at most kChunkMax (64 KB) bytes -> {"offset":N+len}
//                         a chunk is written only once it arrived completely; an offset
//                         below the current one is acknowledged without writing (lost ack)
//   GET  /api/ota/status  -> {"active":...,"offset":...,"size":...}
//   POST /api/ota/finish  -> SHA-256 and image check, switch boot slot, restart
//   POST /api/ota/abort
// The new image boots "on probation" like every OTA (rollback if it does not run healthy).
#include <Arduino.h>

namespace OtaSession {

constexpr size_t kChunkMax = 64 * 1024;
constexpr uint32_t kIdleTimeoutMs = 120000;   // abandoned sessions are aborted

bool active();
// 0 = ok; else HTTP status with message in err
int begin(uint32_t size, const char* sha256Hex, String& err);
uint32_t offset();
uint32_t size();

// Chunk upload, called from the request body handler. startChunk at index 0
// (returns 0 or an HTTP status), addData for every piece, endChunk when complete.
int startChunk(uint32_t offset, size_t total, String& err);
void addData(const uint8_t* data, size_t len);
int endChunk(String& err);

int finish(String& err);
void abort(const char* why);
String statusJson();

}  // namespace OtaSession
