// SPDX-License-Identifier: BSD-2-Clause
// VTPlugInABI.h   what a VideoToolbox decoder plug-in has to look like. The declarations (names, order, packing) are those of WebKit's
// CMBaseObjectSPI.h and VTVideoDecoderSPI.h (Source/ThirdParty/libwebrtc/Source/webrtc/webkit_sdk/WebKit), whose licence is:
/*
 * Copyright (C) 2020 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
#pragma once
#include <VideoToolbox/VideoToolbox.h>
extern "C" {
typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef struct OpaqueCMBaseClass *CMBaseClassID;
#pragma pack(push, 4)
typedef struct {
  CMBaseClassVersion version; size_t derivedStorageSize;
  Boolean (*equal)(CMBaseObjectRef, CMBaseObjectRef); OSStatus (*invalidate)(CMBaseObjectRef); void (*finalize)(CMBaseObjectRef); CFStringRef (*copyDebugDescription)(CMBaseObjectRef);
  OSStatus (*copyProperty)(CMBaseObjectRef, CFStringRef key, CFAllocatorRef, void *valueOut); OSStatus (*setProperty)(CMBaseObjectRef, CFStringRef key, CFTypeRef value);
  OSStatus (*notificationBarrier)(CMBaseObjectRef); const void *protocolTable;
} CMBaseClass;
#pragma pack(pop)
typedef struct { const void *reserved; const CMBaseClass *baseClass; } CMBaseVTable;
CM_EXPORT OSStatus CMDerivedObjectCreate(CFAllocatorRef, const CMBaseVTable *, CMBaseClassID, CMBaseObjectRef *);
CM_EXPORT void *CMBaseObjectGetDerivedStorage(CMBaseObjectRef);

typedef struct OpaqueVTVideoDecoder *VTVideoDecoderRef;
typedef struct OpaqueVTVideoDecoderSession *VTVideoDecoderSession;
typedef struct OpaqueVTVideoDecoderFrame *VTVideoDecoderFrame;
typedef OSStatus (*VTVideoDecoderCreate)(FourCharCode, CFAllocatorRef, VTVideoDecoderRef *);
#pragma pack(push, 4)
typedef struct {
  CMBaseClassVersion version;
  OSStatus (*startSession)(VTVideoDecoderRef, VTVideoDecoderSession, CMVideoFormatDescriptionRef);
  OSStatus (*decodeFrame)(VTVideoDecoderRef, VTVideoDecoderFrame, CMSampleBufferRef, VTDecodeFrameFlags, VTDecodeInfoFlags *);
  OSStatus (*copySupportedPropertyDictionary)(VTVideoDecoderRef, CFDictionaryRef *); OSStatus (*setProperties)(VTVideoDecoderRef, CFDictionaryRef); OSStatus (*copySerializableProperties)(VTVideoDecoderRef, CFDictionaryRef *);
  Boolean (*canAcceptFormatDescription)(VTVideoDecoderRef, CMVideoFormatDescriptionRef); OSStatus (*finishDelayedFrames)(VTVideoDecoderRef);
  OSStatus (*reserved7)(); OSStatus (*reserved8)(); OSStatus (*reserved9)();
} VTVideoDecoderClass;
typedef struct { CMBaseVTable base; const VTVideoDecoderClass *videoDecoderClass; } VTVideoDecoderVTable;
VT_EXPORT CMBaseClassID VTVideoDecoderGetClassID(void);
VT_EXPORT CVPixelBufferPoolRef VTDecoderSessionGetPixelBufferPool(VTVideoDecoderSession);
VT_EXPORT OSStatus VTDecoderSessionSetPixelBufferAttributes(VTVideoDecoderSession, CFDictionaryRef);
VT_EXPORT OSStatus VTDecoderSessionEmitDecodedFrame(VTVideoDecoderSession, VTVideoDecoderFrame, OSStatus, VTDecodeInfoFlags, CVImageBufferRef);
VT_EXPORT OSStatus VTRegisterVideoDecoder(FourCharCode, VTVideoDecoderCreate);
#pragma pack(pop)
}
