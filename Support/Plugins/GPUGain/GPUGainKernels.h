// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause
#pragma once

// The GPU kernel launchers of GPUGain (CudaKernel.cu, MetalKernel.mm, OpenCLKernel.cpp) and their
// status codes, which GPUGain.cpp turns into OFX statuses (throwKernelStatus). p_Components: 1, 3
// or 4; p_ComponentBytes: 1 (bytes), 2 (shorts) or 4 (floats); p_Gain: the four channel gains.

// the status codes returned by the Run*Kernel launchers
enum { kGPUGainKernelOK = 0, kGPUGainKernelFailed = 1, kGPUGainKernelOutOfMemory = 2 };

// p_Stream: the CUDA stream (cudaStream_t, may be NULL); p_Input and p_Output: device pointers
int RunCudaKernel(void* p_Stream, int p_Width, int p_Height, int p_Components, int p_ComponentBytes,
                  const float* p_Gain, const void* p_Input, void* p_Output);

// p_CmdQ: the Metal command queue (id<MTLCommandQueue>); p_Input and p_Output: id<MTLBuffer>
int RunMetalKernel(void* p_CmdQ, int p_Width, int p_Height, int p_Components, int p_ComponentBytes,
                   const float* p_Gain, const void* p_Input, void* p_Output);

// p_CmdQ: the OpenCL command queue (cl_command_queue); p_Input and p_Output: cl_mem buffers
int RunOpenCLKernelBuffers(void* p_CmdQ, int p_Width, int p_Height, int p_Components, int p_ComponentBytes,
                           const float* p_Gain, const void* p_Input, void* p_Output);
// float RGBA OpenCL images (cl_mem)
int RunOpenCLKernelImages(void* p_CmdQ, int p_Width, int p_Height, const float* p_Gain, const void* p_Input,
                          void* p_Output);
