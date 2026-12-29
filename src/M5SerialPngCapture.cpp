// Copyright (c) Matthias Prinke. All rights reserved.
// Licensed under the MIT license. See LICENCE file in the project root.

#include "M5SerialPngCapture.h"

#include <limits.h>
#include <stdlib.h>

namespace {

constexpr uint32_t kPngCrcPolynomial = 0xEDB88320UL;
constexpr uint32_t kAdlerModulus = 65521;
constexpr size_t kDeflateStoredBlockSize = 65535;

uint32_t updatePngCrc(uint32_t crc, const uint8_t* data, size_t length)
{
  for (size_t i = 0; i < length; ++i)
  {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit)
    {
      crc = (crc >> 1) ^ (kPngCrcPolynomial & (0U - (crc & 1U)));
    }
  }
  return crc;
}

void updateAdler32(uint32_t& sum1, uint32_t& sum2,
                   const uint8_t* data, size_t length)
{
  for (size_t i = 0; i < length; ++i)
  {
    sum1 += data[i];
    if (sum1 >= kAdlerModulus)
    {
      sum1 -= kAdlerModulus;
    }
    sum2 += sum1;
    if (sum2 >= kAdlerModulus)
    {
      sum2 -= kAdlerModulus;
    }
  }
}

void writeUint32BigEndian(uint32_t value, uint8_t* output)
{
  output[0] = static_cast<uint8_t>(value >> 24);
  output[1] = static_cast<uint8_t>(value >> 16);
  output[2] = static_cast<uint8_t>(value >> 8);
  output[3] = static_cast<uint8_t>(value);
}

}  // namespace

M5SerialPngCapture::M5SerialPngCapture(Stream& output)
  : _output(output)
{
}

bool M5SerialPngCapture::_write(const uint8_t* data, size_t length)
{
  while (length > 0)
  {
    const size_t written = _output.write(data, length);
    if (written == 0)
    {
      return false;
    }
    data += written;
    length -= written;
  }
  return true;
}

bool M5SerialPngCapture::captureAndSend(M5GFX& display)
{
  if (!display.isReadable())
  {
    return false;
  }

  size_t pngLength = 0;
  void* pngData = display.createPng(
      &pngLength, 0, 0, display.width(), display.height());
  if (pngData != nullptr && pngLength <= UINT32_MAX)
  {
    const uint32_t payloadLength = static_cast<uint32_t>(pngLength);
    const uint8_t lengthBytes[] =
    {
      static_cast<uint8_t>(payloadLength),
      static_cast<uint8_t>(payloadLength >> 8),
      static_cast<uint8_t>(payloadLength >> 16),
      static_cast<uint8_t>(payloadLength >> 24),
    };
    const bool success =
        _write(reinterpret_cast<const uint8_t*>("PNG1"), 4) &&
        _write(lengthBytes, sizeof(lengthBytes)) &&
        _write(static_cast<const uint8_t*>(pngData), pngLength);
    _output.flush();
    display.releasePngMemory();
    return success;
  }

  if (pngData != nullptr)
  {
    display.releasePngMemory();
  }
  return _captureAndSendUncompressed(display);
}

bool M5SerialPngCapture::_captureAndSendUncompressed(M5GFX& display)
{
  const int32_t width = display.width();
  const int32_t height = display.height();
  if (width <= 0 || height <= 0)
  {
    return false;
  }

  const uint64_t rowLength64 = 1ULL + static_cast<uint64_t>(width) * 3ULL;
  const uint64_t rawLength = rowLength64 * static_cast<uint64_t>(height);
  const uint64_t blockCount =
      (rawLength + kDeflateStoredBlockSize - 1) / kDeflateStoredBlockSize;
  const uint64_t idatLength = rawLength + blockCount * 5ULL + 6ULL;
  const uint64_t pngLength = idatLength + 57ULL;
  if (rowLength64 > SIZE_MAX || idatLength > UINT32_MAX ||
      pngLength > UINT32_MAX)
  {
    return false;
  }

  const size_t rowLength = static_cast<size_t>(rowLength64);
  auto* rowBuffer = static_cast<uint8_t*>(malloc(rowLength));
  if (rowBuffer == nullptr)
  {
    return false;
  }

  const uint32_t payloadLength = static_cast<uint32_t>(pngLength);
  const uint8_t frameLength[] =
  {
    static_cast<uint8_t>(payloadLength),
    static_cast<uint8_t>(payloadLength >> 8),
    static_cast<uint8_t>(payloadLength >> 16),
    static_cast<uint8_t>(payloadLength >> 24),
  };
  const uint8_t pngSignature[] =
      {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  uint8_t ihdr[13] = {};
  writeUint32BigEndian(static_cast<uint32_t>(width), ihdr);
  writeUint32BigEndian(static_cast<uint32_t>(height), ihdr + 4);
  ihdr[8] = 8;  // 8 bits per channel
  ihdr[9] = 2;  // truecolour RGB

  if (!_write(reinterpret_cast<const uint8_t*>("PNG1"), 4) ||
      !_write(frameLength, sizeof(frameLength)) ||
      !_write(pngSignature, sizeof(pngSignature)))
  {
    free(rowBuffer);
    return false;
  }

  uint8_t chunkLength[4];
  writeUint32BigEndian(sizeof(ihdr), chunkLength);
  uint32_t chunkCrc =
      updatePngCrc(0xFFFFFFFFUL,
                   reinterpret_cast<const uint8_t*>("IHDR"), 4);
  chunkCrc = updatePngCrc(chunkCrc, ihdr, sizeof(ihdr)) ^ 0xFFFFFFFFUL;
  uint8_t crcBytes[4];
  writeUint32BigEndian(chunkCrc, crcBytes);
  if (!_write(chunkLength, sizeof(chunkLength)) ||
      !_write(reinterpret_cast<const uint8_t*>("IHDR"), 4) ||
      !_write(ihdr, sizeof(ihdr)) ||
      !_write(crcBytes, sizeof(crcBytes)))
  {
    free(rowBuffer);
    return false;
  }

  writeUint32BigEndian(static_cast<uint32_t>(idatLength), chunkLength);
  if (!_write(chunkLength, sizeof(chunkLength)) ||
      !_write(reinterpret_cast<const uint8_t*>("IDAT"), 4))
  {
    free(rowBuffer);
    return false;
  }

  uint32_t idatCrc =
      updatePngCrc(0xFFFFFFFFUL,
                   reinterpret_cast<const uint8_t*>("IDAT"), 4);
  const uint8_t zlibHeader[] = {0x78, 0x01};
  if (!_write(zlibHeader, sizeof(zlibHeader)))
  {
    free(rowBuffer);
    return false;
  }
  idatCrc = updatePngCrc(idatCrc, zlibHeader, sizeof(zlibHeader));

  uint32_t adlerSum1 = 1;
  uint32_t adlerSum2 = 0;
  uint64_t rawRemaining = rawLength;
  uint32_t rowIndex = 0;
  size_t rowOffset = rowLength;
  while (rawRemaining > 0)
  {
    const size_t blockLength = static_cast<size_t>(
        rawRemaining > kDeflateStoredBlockSize
            ? kDeflateStoredBlockSize
            : rawRemaining);
    const uint16_t blockLength16 = static_cast<uint16_t>(blockLength);
    const uint16_t inverseBlockLength =
        static_cast<uint16_t>(~blockLength16);
    const uint8_t blockHeader[] =
    {
      static_cast<uint8_t>(rawRemaining == blockLength ? 1 : 0),
      static_cast<uint8_t>(blockLength16),
      static_cast<uint8_t>(blockLength16 >> 8),
      static_cast<uint8_t>(inverseBlockLength),
      static_cast<uint8_t>(inverseBlockLength >> 8),
    };
    if (!_write(blockHeader, sizeof(blockHeader)))
    {
      free(rowBuffer);
      return false;
    }
    idatCrc = updatePngCrc(idatCrc, blockHeader, sizeof(blockHeader));

    size_t blockRemaining = blockLength;
    while (blockRemaining > 0)
    {
      if (rowOffset == rowLength)
      {
        if (rowIndex >= static_cast<uint32_t>(height))
        {
          free(rowBuffer);
          return false;
        }
        rowBuffer[0] = 0;  // PNG filter type: None
        display.readRectRGB(0, static_cast<int32_t>(rowIndex), width, 1,
                            rowBuffer + 1);
        ++rowIndex;
        rowOffset = 0;
      }

      const size_t bytesToWrite =
          blockRemaining < rowLength - rowOffset
              ? blockRemaining
              : rowLength - rowOffset;
      const uint8_t* bytes = rowBuffer + rowOffset;
      if (!_write(bytes, bytesToWrite))
      {
        free(rowBuffer);
        return false;
      }
      idatCrc = updatePngCrc(idatCrc, bytes, bytesToWrite);
      updateAdler32(adlerSum1, adlerSum2, bytes, bytesToWrite);
      rowOffset += bytesToWrite;
      blockRemaining -= bytesToWrite;
    }
    rawRemaining -= blockLength;
  }

  const uint32_t adler32 = (adlerSum2 << 16) | adlerSum1;
  uint8_t adlerBytes[4];
  writeUint32BigEndian(adler32, adlerBytes);
  if (!_write(adlerBytes, sizeof(adlerBytes)))
  {
    free(rowBuffer);
    return false;
  }
  idatCrc = updatePngCrc(idatCrc, adlerBytes, sizeof(adlerBytes)) ^
            0xFFFFFFFFUL;
  writeUint32BigEndian(idatCrc, crcBytes);
  if (!_write(crcBytes, sizeof(crcBytes)))
  {
    free(rowBuffer);
    return false;
  }

  writeUint32BigEndian(0, chunkLength);
  chunkCrc =
      updatePngCrc(0xFFFFFFFFUL,
                   reinterpret_cast<const uint8_t*>("IEND"), 4) ^
      0xFFFFFFFFUL;
  writeUint32BigEndian(chunkCrc, crcBytes);
  const bool success =
      _write(chunkLength, sizeof(chunkLength)) &&
      _write(reinterpret_cast<const uint8_t*>("IEND"), 4) &&
      _write(crcBytes, sizeof(crcBytes));
  _output.flush();
  free(rowBuffer);
  return success;
}

void M5SerialPngCapture::handleScreenshotRequest(M5GFX& display)
{
  if (_output.available() > 0 && _output.read() == 's' &&
      !captureAndSend(display))
  {
    _output.println("SCREENSHOT_ERROR");
  }
}
