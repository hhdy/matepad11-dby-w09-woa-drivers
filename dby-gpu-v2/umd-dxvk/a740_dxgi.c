#include "a740_vk_bootstrap.h"
/*
 * Adreno 740 Pure-DXVK WDDM D3D11 UMD 鈥?DXGI Present, Blt/Blt1 (GPU Stretch/Convert), Rotation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Adapted from Droid-VM/virtio-d3d11 dxgi.c & Triton blit shaders.
 */
#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "a740_d11_common.h"
#include "a740_dxvk.h"
#include <tritonBlitShaders.h>

/* =========================================================================
 * Kernel Present Context (NodeOrdinal=0, EngineAffinity=1 for MultiEngineAware KMD)
 * ========================================================================= */
static HRESULT a740_ensure_km_context_locked(A740D11Device *device) {
    if (device->base.hKMContext)
        return S_OK;
    if (!device->base.KTCallbacks.pfnCreateContextCb)
        return E_FAIL;

    D3DDDICB_CREATECONTEXT cc = {0};
    cc.NodeOrdinal    = 0;
    cc.EngineAffinity = 1; /* Required by Adreno740.sys MultiEngineAware KMD */

    HRESULT hr = device->base.KTCallbacks.pfnCreateContextCb(device->base.hRTDevice.handle, &cc);
    if (FAILED(hr) || !cc.hContext) {
        A740_ERR("CreateContextCb(Node=0 Affinity=1) failed hr=0x%08lx", (unsigned long)hr);
        return FAILED(hr) ? hr : E_FAIL;
    }
    device->base.hKMContext = cc.hContext;
    return S_OK;
}

/* =========================================================================
 * Thread-Safe GPU-Done Fence Synchronization (DXVK ID3D11Fence + Event Pool)
 * ========================================================================= */
static HANDLE a740_acquire_event_locked(A740D11Device *device, int *out_slot) {
    for (UINT i = 0; i < device->base.presentEventPoolCount; i++) {
        if (device->base.presentEventPool[i] && !device->base.presentEventPoolArmed[i]) {
            device->base.presentEventPoolArmed[i] = TRUE;
            ResetEvent(device->base.presentEventPool[i]);
            *out_slot = (int)i;
            return device->base.presentEventPool[i];
        }
    }
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!ev) {
        *out_slot = -1;
        return NULL;
    }
    if (device->base.presentEventPoolCount < TRITON_PRESENT_EVENT_POOL) {
        UINT idx = device->base.presentEventPoolCount++;
        device->base.presentEventPool[idx] = ev;
        device->base.presentEventPoolArmed[idx] = TRUE;
        *out_slot = (int)idx;
    } else {
        *out_slot = -1;
    }
    return ev;
}

#ifndef D3DDDIERR_DEVICEREMOVED
#define D3DDDIERR_DEVICEREMOVED ((HRESULT)0x88760870L)
#endif

HRESULT a740_sync_gpu_paced(A740D11Device *device, UINT run_ahead) {
    if (!device->base.pCtx1)
        return S_OK;

    if (device->base.pDev1 && FAILED(ID3D11Device1_GetDeviceRemovedReason(device->base.pDev1))) {
        device->base.presentFenceDisabled = TRUE;
        tritonSetError(&device->base, D3DDDIERR_DEVICEREMOVED);
        return D3DDDIERR_DEVICEREMOVED;
    }

    if (!device->base.presentLockInit) {
        if (device->base.pDev1) {
            if (FAILED(DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands(device->base.pDev1)))
                ID3D11DeviceContext1_Flush(device->base.pCtx1);
        } else {
            ID3D11DeviceContext1_Flush(device->base.pCtx1);
        }
        return S_OK;
    }

    EnterCriticalSection(&device->base.presentLock);
    if (!device->base.presentFenceReady || device->base.presentFenceDisabled ||
        !device->base.pPresentFence || !device->base.pCtx4) {
        if (device->base.pDev1) {
            if (FAILED(DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands(device->base.pDev1)))
                ID3D11DeviceContext1_Flush(device->base.pCtx1);
        } else {
            ID3D11DeviceContext1_Flush(device->base.pCtx1);
        }
        LeaveCriticalSection(&device->base.presentLock);
        return S_OK;
    }

    UINT64 sig_val = ++device->base.presentFenceValue;
    HRESULT hr = ID3D11DeviceContext4_Signal(device->base.pCtx4, device->base.pPresentFence, sig_val);
    if (device->base.pDev1) {
        /* 0x055I: Push DXVK's CS queue all the way into KMD RING[2] FIFO regardless of run_ahead
         * so Bo->LastFence is stamped BEFORE pfnPresentCb hands the buffer to DWM or EngThread::Blt(). */
        if (FAILED(DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands(device->base.pDev1)))
            ID3D11DeviceContext1_Flush(device->base.pCtx1);
    } else {
        ID3D11DeviceContext1_Flush(device->base.pCtx1);
    }
    if (FAILED(hr)) {
        LeaveCriticalSection(&device->base.presentLock);
        return hr;
    }

    /* Dedicated presentation fence history: wait on presented frame (N - run_ahead)
     * rather than subtracting run_ahead from the shared fence timeline, so external
     * resource retirements in a740_destroy_resource() never collapse CPU/GPU overlap.
     * run_ahead == 0 performs a full synchronous drain. */
    device->paced_present_values[device->paced_present_cursor & 3u] = sig_val;
    device->paced_present_cursor++;
    if (device->paced_present_count < 4u)
        device->paced_present_count++;

    UINT64 wait_val = 0ULL;
    if (run_ahead == 0u) {
        wait_val = sig_val;
    } else {
        UINT eff_ahead = (run_ahead > 3u) ? 3u : run_ahead;
        if (device->paced_present_count > eff_ahead) {
            UINT idx = (device->paced_present_cursor - 1u - eff_ahead) & 3u;
            wait_val = device->paced_present_values[idx];
        }
    }
    if (wait_val == 0ULL) {
        LeaveCriticalSection(&device->base.presentLock);
        return S_OK;
    }

    int slot = -1;
    HANDLE ev = a740_acquire_event_locked(device, &slot);
    if (!ev) {
        LeaveCriticalSection(&device->base.presentLock);
        return HRESULT_FROM_WIN32(GetLastError());
    }

    hr = ID3D11Fence_SetEventOnCompletion(device->base.pPresentFence, wait_val, ev);
    if (FAILED(hr)) {
        if (slot >= 0)
            device->base.presentEventPoolArmed[slot] = FALSE;
        else
            CloseHandle(ev);
        LeaveCriticalSection(&device->base.presentLock);
        return hr;
    }
    LeaveCriticalSection(&device->base.presentLock);

    /* Wait outside presentLock so concurrent DWM swapchains overlap waits cleanly. */
    DWORD wait = WaitForSingleObject(ev, TRITON_PRESENT_DEADLINE_MS * (TRITON_PRESENT_MAX_EXTENSIONS + 1));

    EnterCriticalSection(&device->base.presentLock);
    if (slot >= 0) {
        if (wait == WAIT_OBJECT_0)
            device->base.presentEventPoolArmed[slot] = FALSE;
        /* If timed out, keep Armed=TRUE so no future present reuses a still-armed event. */
    } else if (wait == WAIT_OBJECT_0) {
        CloseHandle(ev);
    }
    LeaveCriticalSection(&device->base.presentLock);

    if (wait != WAIT_OBJECT_0) {
        UINT64 completed = 0ULL;
        if (device->base.pPresentFence)
            completed = ID3D11Fence_GetCompletedValue(device->base.pPresentFence);
        A740_WARN("sync_gpu_paced: wait timed out (wait=%lu val=%llu done=%llu sig=%llu ahead=%u)",
                  (unsigned long)wait, (unsigned long long)wait_val,
                  (unsigned long long)completed, (unsigned long long)sig_val, run_ahead);
        if (completed == (~0ULL) ||
            (device->base.pDev1 && FAILED(ID3D11Device1_GetDeviceRemovedReason(device->base.pDev1)))) {
            device->base.presentFenceDisabled = TRUE;
            tritonSetError(&device->base, D3DDDIERR_DEVICEREMOVED);
            return D3DDDIERR_DEVICEREMOVED;
        }
        if (completed < wait_val) {
            return (wait == WAIT_FAILED) ? E_FAIL : ((HRESULT)0x887A000AL); /* DXGI_ERROR_WAS_STILL_DRAWING */
        }
    }
    if (device->base.pDev1 && FAILED(ID3D11Device1_GetDeviceRemovedReason(device->base.pDev1))) {
        device->base.presentFenceDisabled = TRUE;
        tritonSetError(&device->base, D3DDDIERR_DEVICEREMOVED);
        return D3DDDIERR_DEVICEREMOVED;
    }
    return S_OK;
}

HRESULT a740_sync_gpu_done(A740D11Device *device) {
    return a740_sync_gpu_paced(device, 0u);
}

/* =========================================================================
 * DBY-W09 Phase 4: UEFI GOP Primary Framebuffer Present Bridge ('EPRS')
 * ========================================================================= */
#define DBY_ELISH_ESCAPE_PRESENT_MAGIC 0x53525045u
struct dby_elish_escape_present {
    unsigned int magic;
    unsigned int width;
    unsigned int height;
    unsigned int pitch;
    unsigned int flags;
    unsigned int reserved;
    unsigned long long pixels;
};

#define DBY_ELISH_ESCAPE_FBINFO_MAGIC 0x51424645u /* "EFBQ" */
#define DBY_ELISH_ESCAPE_ROT_MAGIC    0x544F5245u /* "EROT" */
#define DBY_ELISH_ESCAPE_FLIP_MAGIC   0x504C4645u /* "EFLP" */
#define DBY_ELISH_FLIP_QUERY          0xFFFFFFFEu
#define DBY_ELISH_FLIP_WAIT           0xFFFFFFFFu
#define DBY_ELISH_FB_GPU_SPAN         0x01000000ull

struct dby_elish_escape_fbinfo {
    unsigned int magic;
    unsigned int version;
    unsigned int width, height;
    unsigned int pitch;
    unsigned int format;
    unsigned long long gpu_va;
    unsigned long long size;
};

struct dby_elish_escape_rot {
    unsigned int magic;
    unsigned int version;
    unsigned int rotation;
    unsigned int reserved;
};

struct dby_elish_escape_flip {
    unsigned int magic;
    unsigned int buffer;
    unsigned int max_wait_us;
    unsigned int version;
    unsigned int front;
    unsigned int pending;
    unsigned int waited_us;
    unsigned int timeouts;
    unsigned long long gpu_va1;
    unsigned long long gpu_va2;
};

#define DBY_ELISH_ESCAPE_DIRECT_FLIP_MAGIC 0x504C4644u
#define DBY_ELISH_DFLP_FLAG_RELEASE        1u
#define DBY_ELISH_DFLP_FLAG_ASYNC_FENCE    4u
#define DBY_ELISH_ESCAPE_DIRECT_PIN_MAGIC  0x4E495044u /* "DPIN" */

struct dby_elish_escape_direct_pin {
    unsigned int magic;
    unsigned int width;
    unsigned int height;
    unsigned int pitch;
    unsigned int km_alloc;
    unsigned int status;
    unsigned long long cpu_va;
    unsigned long long size;
    unsigned int iova;
    unsigned int slot;
    unsigned int cache_hit;
    unsigned int reserved;
};

struct dby_elish_escape_direct_flip {
    unsigned int magic;
    unsigned int width;
    unsigned int height;
    unsigned int pitch;
    unsigned int flags;
    unsigned int status;
    unsigned long long cpu_va;
    unsigned long long size;
    unsigned int iova;
    unsigned int slot;
    unsigned int cache_hit;
    unsigned int waited_us;
};

typedef unsigned (*PFN_elish_ext_register)(unsigned long long iova, unsigned long long size, void *cpu);
typedef void     (*PFN_elish_ext_unregister)(unsigned token);

static HRESULT a740_dxgi_blt_stretch(
    A740D11Device *device,
    A740D11Resource *dst, UINT dst_sub,
    A740D11Resource *src, UINT src_sub,
    const DXGI_DDI_ARG_BLT1 *pArgs);

static BOOL dby_fb_escape(A740D11Device *device, void *buf, UINT sz);

static void dby_flip_enqueue(
    A740D11Device *device,
    UINT64 fence,
    UINT buf,
    BOOL is_direct,
    UINT64 cpu_va,
    UINT64 size)
{
    EnterCriticalSection(&device->dby_flip_lock);
    if (device->dby_flip_q_count >= 4u) {
        LeaveCriticalSection(&device->dby_flip_lock);
        if (device->dby_flip_space_ev)
            WaitForSingleObject(device->dby_flip_space_ev, 500u);
        EnterCriticalSection(&device->dby_flip_lock);
        if (device->dby_flip_q_count >= 4u) {
            /* Safety valve: never deadlock DWM if worker is stalled; drop oldest entry */
            device->dby_flip_q_head = (device->dby_flip_q_head + 1u) & 3u;
            device->dby_flip_q_count--;
        }
    }
    UINT idx = device->dby_flip_q_tail;
    device->dby_flip_q[idx].fence     = fence;
    device->dby_flip_q[idx].buf       = buf;
    device->dby_flip_q[idx].is_direct = is_direct;
    device->dby_flip_q[idx].cpu_va    = cpu_va;
    device->dby_flip_q[idx].size      = size;
    device->dby_flip_q_tail           = (idx + 1u) & 3u;
    device->dby_flip_q_count++;
    if (device->dby_flip_q_count >= 4u && device->dby_flip_space_ev)
        ResetEvent(device->dby_flip_space_ev);
    if (device->dby_flip_idle_ev)
        ResetEvent(device->dby_flip_idle_ev);
    LeaveCriticalSection(&device->dby_flip_lock);
    if (device->dby_flip_kick_ev)
        SetEvent(device->dby_flip_kick_ev);
}

static DWORD WINAPI dby_flip_thread_proc(LPVOID arg) {
    A740D11Device *device = (A740D11Device *)arg;
    while (WaitForSingleObject(device->dby_flip_kick_ev, INFINITE) == WAIT_OBJECT_0) {
        for (;;) {
            EnterCriticalSection(&device->dby_flip_lock);
            if (InterlockedCompareExchange(&device->dby_flip_stop, 0, 0) != 0) {
                device->dby_flip_q_count  = 0u;
                device->dby_flip_in_flight = FALSE;
                if (device->dby_flip_idle_ev)  SetEvent(device->dby_flip_idle_ev);
                if (device->dby_flip_space_ev) SetEvent(device->dby_flip_space_ev);
                LeaveCriticalSection(&device->dby_flip_lock);
                return 0u;
            }
            if (device->dby_flip_q_count == 0u) {
                device->dby_flip_in_flight = FALSE;
                if (device->dby_flip_idle_ev)  SetEvent(device->dby_flip_idle_ev);
                if (device->dby_flip_space_ev) SetEvent(device->dby_flip_space_ev);
                LeaveCriticalSection(&device->dby_flip_lock);
                break;
            }
            /* Coalesce superseded direct-flip frames whose newer frame is already GPU-complete */
            if (device->dby_flip_q_count > 1u && device->base.pPresentFence) {
                UINT64 done_fence = 0ULL;
                if (device->base.presentLockInit) EnterCriticalSection(&device->base.presentLock);
                if (device->base.pPresentFence)
                    done_fence = ID3D11Fence_GetCompletedValue(device->base.pPresentFence);
                if (device->base.presentLockInit) LeaveCriticalSection(&device->base.presentLock);
                while (device->dby_flip_q_count > 1u) {
                    UINT h0 = device->dby_flip_q_head;
                    UINT h1 = (h0 + 1u) & 3u;
                    if (device->dby_flip_q[h0].is_direct &&
                        device->dby_flip_q[h1].is_direct &&
                        device->dby_flip_q[h1].fence <= done_fence) {
                        device->dby_flip_q_head = h1;
                        device->dby_flip_q_count--;
                    } else {
                        break;
                    }
                }
            }
            UINT idx          = device->dby_flip_q_head;
            UINT64 fence      = device->dby_flip_q[idx].fence;
            UINT buf          = device->dby_flip_q[idx].buf;
            BOOL is_direct    = device->dby_flip_q[idx].is_direct;
            UINT64 direct_va  = device->dby_flip_q[idx].cpu_va;
            UINT64 direct_sz  = device->dby_flip_q[idx].size;
            device->dby_flip_q_head = (idx + 1u) & 3u;
            device->dby_flip_q_count--;
            device->dby_flip_in_flight = TRUE;
            if (device->dby_flip_space_ev)
                SetEvent(device->dby_flip_space_ev);
            LeaveCriticalSection(&device->dby_flip_lock);

            if (device->base.pPresentFence && device->dby_flip_fence_ev && fence != 0ULL) {
                BOOL need_wait = FALSE;
                HRESULT fhr = E_FAIL;
                if (device->base.presentLockInit) EnterCriticalSection(&device->base.presentLock);
                if (device->base.pPresentFence &&
                    ID3D11Fence_GetCompletedValue(device->base.pPresentFence) < fence) {
                    fhr = ID3D11Fence_SetEventOnCompletion(
                        device->base.pPresentFence, fence, device->dby_flip_fence_ev);
                    need_wait = SUCCEEDED(fhr);
                }
                if (device->base.presentLockInit) LeaveCriticalSection(&device->base.presentLock);
                if (need_wait) {
                    WaitForSingleObject(device->dby_flip_fence_ev, 1000u);
                }
            }
            if (is_direct) {
                struct dby_elish_escape_direct_flip df;
                memset(&df, 0, sizeof(df));
                df.magic  = DBY_ELISH_ESCAPE_DIRECT_FLIP_MAGIC;
                df.width  = device->dby_fb_w;
                df.height = device->dby_fb_h;
                df.pitch  = device->dby_fb_w * 4u;
                df.cpu_va = direct_va;
                df.size   = direct_sz;
                if (dby_fb_escape(device, &df, (UINT)sizeof(df)) && df.status != 0u) {
                    InterlockedIncrement((volatile LONG *)&device->dby_direct_flip_count);
                }
            } else {
                struct dby_elish_escape_flip fl;
                memset(&fl, 0, sizeof(fl));
                fl.magic  = DBY_ELISH_ESCAPE_FLIP_MAGIC;
                fl.buffer = buf;
                if (dby_fb_escape(device, &fl, (UINT)sizeof(fl))) {
                    device->dby_fb_front = buf;
                    /* With 2 buffers, wait for hardware MDP VSync to latch `buf` so the previous
                     * front buffer (buf ^ 1) is no longer scanning out before GPU blits the next frame.
                     * With 3 buffers, (buf + 1) % 3 is neither scanning out nor pending, and KMD's
                     * next flip waits for `buf` to latch before programming it, eliminating VSync stall. */
                    if (device->dby_fb_count < 3u) {
                        struct dby_elish_escape_flip fw;
                        memset(&fw, 0, sizeof(fw));
                        fw.magic       = DBY_ELISH_ESCAPE_FLIP_MAGIC;
                        fw.buffer      = DBY_ELISH_FLIP_WAIT;
                        fw.max_wait_us = 20000u;
                        (void)dby_fb_escape(device, &fw, (UINT)sizeof(fw));
                    }
                }
            }
        }
    }
    return 0u;
}

void a740_dby_direct_release_va(A740D11Device *device, void *cpu_va) {
    if (!device)
        return;
    if (device->dby_flip_thread && device->dby_flip_idle_ev)
        WaitForSingleObject(device->dby_flip_idle_ev, 500u);
    struct dby_elish_escape_direct_flip df;
    memset(&df, 0, sizeof(df));
    df.magic  = DBY_ELISH_ESCAPE_DIRECT_FLIP_MAGIC;
    df.flags  = DBY_ELISH_DFLP_FLAG_RELEASE;
    df.cpu_va = (unsigned long long)(uintptr_t)cpu_va;
    (void)dby_fb_escape(device, &df, (UINT)sizeof(df));
}

void a740_dby_fb_cleanup(A740D11Device *device) {
    if (!device)
        return;
    if (device->dby_flip_thread) {
        InterlockedExchange(&device->dby_flip_stop, 1);
        if (device->dby_flip_kick_ev)
            SetEvent(device->dby_flip_kick_ev);
        if (device->dby_flip_space_ev)
            SetEvent(device->dby_flip_space_ev);
        WaitForSingleObject(device->dby_flip_thread, 2000u);
        CloseHandle(device->dby_flip_thread);
        device->dby_flip_thread = NULL;
    }
    if (device->dby_flip_kick_ev)  { CloseHandle(device->dby_flip_kick_ev);  device->dby_flip_kick_ev  = NULL; }
    if (device->dby_flip_space_ev) { CloseHandle(device->dby_flip_space_ev); device->dby_flip_space_ev = NULL; }
    if (device->dby_flip_idle_ev)  { CloseHandle(device->dby_flip_idle_ev);  device->dby_flip_idle_ev  = NULL; }
    if (device->dby_flip_fence_ev) { CloseHandle(device->dby_flip_fence_ev); device->dby_flip_fence_ev = NULL; }
    if (device->dby_flip_lock_init) {
        DeleteCriticalSection(&device->dby_flip_lock);
        device->dby_flip_lock_init = FALSE;
    }
    device->dby_flip_q_head    = 0u;
    device->dby_flip_q_tail    = 0u;
    device->dby_flip_q_count   = 0u;
    device->dby_flip_in_flight = FALSE;
    device->dby_flip_stop      = 0;
    a740_dby_direct_release_va(device, NULL);
    HMODULE hVk = a740_vk_get_icd_module();
    PFN_elish_ext_unregister pfnUnreg = hVk
        ? (PFN_elish_ext_unregister)(void *)GetProcAddress(hVk, "elish_ext_unregister")
        : NULL;
    for (UINT b = 0u; b < 3u; b++) {
        A740D11Resource *r = device->dby_fb_res[b];
        if (r) {
            if (r->base.pResource) {
                ID3D11Resource_Release(r->base.pResource);
                r->base.pResource = NULL;
            }
            if (r->vk_image != VK_NULL_HANDLE && device->vk_dev && device->vk_DestroyImage) {
                device->vk_DestroyImage(device->vk_dev, r->vk_image, NULL);
                r->vk_image = VK_NULL_HANDLE;
            }
            if (r->vk_memory != VK_NULL_HANDLE && device->vk_dev && device->vk_FreeMemory) {
                device->vk_FreeMemory(device->vk_dev, r->vk_memory, NULL);
                r->vk_memory = VK_NULL_HANDLE;
            }
            free(r);
            device->dby_fb_res[b] = NULL;
        }
        if (device->dby_fb_tok[b] != 0u) {
            if (pfnUnreg)
                pfnUnreg(device->dby_fb_tok[b]);
            device->dby_fb_tok[b] = 0u;
        }
    }
    device->dby_fb_state  = 0;
    device->dby_fb_double = FALSE;
    device->dby_fb_count  = 0u;
    device->dby_fb_front  = 0u;
    device->dby_fb_w      = 0u;
    device->dby_fb_h      = 0u;
}

static BOOL dby_fb_escape(A740D11Device *device, void *buf, UINT sz) {
    if (!device || !device->base.pAdapter || !device->base.pAdapter->hRTAdapter.handle ||
        !device->base.KTCallbacks.pfnEscapeCb)
        return FALSE;
    D3DDDICB_ESCAPE cb;
    memset(&cb, 0, sizeof(cb));
    cb.hDevice               = device->base.hRTDevice.handle;
    cb.pPrivateDriverData    = buf;
    cb.PrivateDriverDataSize = sz;
    return SUCCEEDED(device->base.KTCallbacks.pfnEscapeCb(device->base.pAdapter->hRTAdapter.handle, &cb));
}

static BOOL dby_fb_gpu_init(A740D11Device *device) {
    if (device->dby_fb_state != 0)
        return device->dby_fb_state > 0;

    if (!device->vk_dev || !device->vk_GetImageSubresourceLayout || !device->base.pDev1) {
        device->dby_fb_state = -1;
        return FALSE;
    }

    /* On cold boot, DWM may present before KMD finishes mapping ELISH_FB_GPU_VA.
     * Retry EFBQ every 30 frames instead of permanently locking into CPU EPRS fallback. */
    if ((device->dby_fb_frame_cnt++ % 30u) != 0u)
        return FALSE;

    struct dby_elish_escape_fbinfo fbi;
    memset(&fbi, 0, sizeof(fbi));
    fbi.magic = DBY_ELISH_ESCAPE_FBINFO_MAGIC;
    if (!dby_fb_escape(device, &fbi, (UINT)sizeof(fbi)) ||
        fbi.width == 0u || fbi.height == 0u || fbi.pitch < fbi.width * 4u || fbi.gpu_va == 0ull) {
        if (device->dby_fb_frame_cnt <= 31u)
            A740_WARN("DBY-FB: EFBQ not ready yet -> temporary CPU GOP fallback (will retry)");
        return FALSE;
    }

    HMODULE hVk = a740_vk_get_icd_module();
    PFN_elish_ext_register pfnReg = hVk
        ? (PFN_elish_ext_register)(void *)GetProcAddress(hVk, "elish_ext_register")
        : NULL;
    if (!pfnReg) {
        A740_WARN("DBY-FB: elish_ext_register not found -> CPU GOP fallback");
        device->dby_fb_state = -1;
        return FALSE;
    }

    struct dby_elish_escape_flip flq;
    memset(&flq, 0, sizeof(flq));
    flq.magic  = DBY_ELISH_ESCAPE_FLIP_MAGIC;
    flq.buffer = DBY_ELISH_FLIP_QUERY;
    BOOL fl_ok = dby_fb_escape(device, &flq, (UINT)sizeof(flq));
    BOOL dbl = (fl_ok && flq.gpu_va1 != 0ull) ? TRUE : FALSE;
    BOOL trp = (dbl && flq.gpu_va2 != 0ull) ? TRUE : FALSE;

    unsigned long long vas[3] = { fbi.gpu_va, dbl ? flq.gpu_va1 : 0ull, trp ? flq.gpu_va2 : 0ull };
    unsigned long long span = (fbi.size + 4095ull) & ~4095ull;
    if (span < DBY_ELISH_FB_GPU_SPAN)
        span = DBY_ELISH_FB_GPU_SPAN;

    D3D11_TEXTURE2D_DESC1 desc = {
        .Width          = fbi.width,
        .Height         = fbi.height,
        .MipLevels      = 1u,
        .ArraySize      = 1u,
        .Format         = DXGI_FORMAT_B8G8R8A8_UNORM,
        .SampleDesc     = { 1u, 0u },
        .Usage          = D3D11_USAGE_DEFAULT,
        .BindFlags      = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
        .CPUAccessFlags = 0u,
        .MiscFlags      = D3D11_RESOURCE_MISC_SHARED,
        .TextureLayout  = D3D11_TEXTURE_LAYOUT_UNDEFINED,
    };

    UINT nbuf = trp ? 3u : (dbl ? 2u : 1u);
    for (UINT b = 0u; b < nbuf; b++) {
        uint32_t tok = pfnReg(vas[b], span, NULL);
        if (tok == 0u) {
            A740_WARN("DBY-FB: elish_ext_register(%u, va=0x%llx) failed", b, vas[b]);
            a740_dby_fb_cleanup(device);
            device->dby_fb_state = -1;
            return FALSE;
        }
        device->dby_fb_tok[b] = tok;

        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImage img = VK_NULL_HANDLE;
        HRESULT hr = a740_create_or_import_vk_image(
            device, &desc, VK_IMAGE_TILING_LINEAR, NULL, tok, &mem, &img, NULL, NULL);
        if (FAILED(hr) || img == VK_NULL_HANDLE) {
            A740_WARN("DBY-FB: import VkImage(%u, tok=0x%x) failed hr=0x%08lx", b, tok, (unsigned long)hr);
            a740_dby_fb_cleanup(device);
            device->dby_fb_state = -1;
            return FALSE;
        }

        VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u };
        VkSubresourceLayout lay;
        memset(&lay, 0, sizeof(lay));
        device->vk_GetImageSubresourceLayout(device->vk_dev, img, &sub, &lay);
        if (lay.offset != 0u || (UINT)lay.rowPitch != fbi.pitch) {
            A740_WARN("DBY-FB: layout mismatch off=%llu pitch=%llu (want %u) -> fallback",
                      (unsigned long long)lay.offset, (unsigned long long)lay.rowPitch, fbi.pitch);
            device->vk_DestroyImage(device->vk_dev, img, NULL);
            device->vk_FreeMemory(device->vk_dev, mem, NULL);
            a740_dby_fb_cleanup(device);
            device->dby_fb_state = -1;
            return FALSE;
        }

        ID3D11Texture2D *tex = NULL;
        hr = DXVK_IDXGIVkInteropDevice1_CreateTexture2DFromVkImageEx(
            device->base.pDev1, &desc, img, TRUE, TRUE, &tex);
        if (FAILED(hr) || !tex) {
            A740_WARN("DBY-FB: CreateTexture2DFromVkImageEx(%u) failed hr=0x%08lx", b, (unsigned long)hr);
            device->vk_DestroyImage(device->vk_dev, img, NULL);
            device->vk_FreeMemory(device->vk_dev, mem, NULL);
            a740_dby_fb_cleanup(device);
            device->dby_fb_state = -1;
            return FALSE;
        }

        A740D11Resource *r = (A740D11Resource *)calloc(1, sizeof(A740D11Resource));
        if (!r) {
            ID3D11Texture2D_Release(tex);
            device->vk_DestroyImage(device->vk_dev, img, NULL);
            device->vk_FreeMemory(device->vk_dev, mem, NULL);
            a740_dby_fb_cleanup(device);
            device->dby_fb_state = -1;
            return FALSE;
        }
        r->base.Dimension          = D3D10DDIRESOURCE_TEXTURE2D;
        r->base.Format             = DXGI_FORMAT_B8G8R8A8_UNORM;
        r->base.Width              = fbi.width;
        r->base.Height             = fbi.height;
        r->base.Depth              = 1u;
        r->base.MipLevels          = 1u;
        r->base.ArraySize          = 1u;
        r->base.SampleDesc.Count   = 1u;
        r->base.SampleDesc.Quality = 0u;
        r->base.pResource          = (ID3D11Resource *)tex;
        r->vk_image                = img;
        r->vk_memory               = mem;
        device->dby_fb_res[b]      = r;
    }

    device->dby_fb_w         = fbi.width;
    device->dby_fb_h         = fbi.height;
    device->dby_fb_double    = dbl;
    device->dby_fb_count     = nbuf;
    device->dby_fb_front     = (nbuf > 1u && flq.front < nbuf) ? flq.front : 0u;
    device->dby_fb_next_back = (nbuf > 1u) ? ((device->dby_fb_front + 1u) % nbuf) : 0u;
    device->dby_fb_state     = 1;
    if (dbl && !device->dby_flip_thread && device->base.presentFenceReady &&
        device->base.pPresentFence && device->base.pCtx4) {
        InitializeCriticalSection(&device->dby_flip_lock);
        device->dby_flip_lock_init = TRUE;
        device->dby_flip_q_head    = 0u;
        device->dby_flip_q_tail    = 0u;
        device->dby_flip_q_count   = 0u;
        device->dby_flip_in_flight = FALSE;
        device->dby_flip_stop      = 0;
        device->dby_flip_kick_ev   = CreateEventW(NULL, FALSE, FALSE, NULL);
        device->dby_flip_space_ev  = CreateEventW(NULL, TRUE,  TRUE,  NULL);
        device->dby_flip_idle_ev   = CreateEventW(NULL, TRUE,  TRUE,  NULL);
        device->dby_flip_fence_ev  = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (device->dby_flip_kick_ev && device->dby_flip_space_ev &&
            device->dby_flip_idle_ev && device->dby_flip_fence_ev) {
            device->dby_flip_thread = CreateThread(NULL, 0, dby_flip_thread_proc, device, 0, NULL);
            if (device->dby_flip_thread)
                SetThreadPriority(device->dby_flip_thread, THREAD_PRIORITY_ABOVE_NORMAL);
        }
        if (!device->dby_flip_thread) {
            if (device->dby_flip_kick_ev)  { CloseHandle(device->dby_flip_kick_ev);  device->dby_flip_kick_ev  = NULL; }
            if (device->dby_flip_space_ev) { CloseHandle(device->dby_flip_space_ev); device->dby_flip_space_ev = NULL; }
            if (device->dby_flip_idle_ev)  { CloseHandle(device->dby_flip_idle_ev);  device->dby_flip_idle_ev  = NULL; }
            if (device->dby_flip_fence_ev) { CloseHandle(device->dby_flip_fence_ev); device->dby_flip_fence_ev = NULL; }
            DeleteCriticalSection(&device->dby_flip_lock);
            device->dby_flip_lock_init = FALSE;
        }
    }
    A740_INFO("DBY-FB: GPU direct scanout ready %ux%u pitch=%u nbuf=%u double=%d triple=%d async=%d va0=0x%llx va1=0x%llx va2=0x%llx",
              fbi.width, fbi.height, fbi.pitch, nbuf, dbl ? 1 : 0, trp ? 1 : 0, device->dby_flip_thread ? 1 : 0, vas[0], vas[1], vas[2]);
    return TRUE;
}

static BOOL dby_probe_async_dflp(A740D11Device *device) {
    if (!device)
        return FALSE;
    if (device->dby_async_dflp_probed)
        return device->dby_async_dflp;
    device->dby_async_dflp_probed = TRUE;
    device->dby_async_dflp = FALSE;
    struct {
        unsigned magic;
        unsigned nr;
        unsigned size;
        int      ret;
        unsigned char data[1024]; /* TOPAZGPU_ESC_MAX_DATA: KMD checks >= sizeof(topazgpu_escape) */
    } esc;
    struct {
        int major, minor, patch;
        char name[16];
    } ver;
    memset(&esc, 0, sizeof(esc));
    memset(&ver, 0, sizeof(ver));
    esc.magic = 0x55504754u; /* 'TGPU' */
    esc.nr    = 0x1000u;     /* TOPAZGPU_NR_VERSION */
    esc.size  = (unsigned)sizeof(ver);
    if (dby_fb_escape(device, &esc, (UINT)sizeof(esc)) && esc.ret == 0) {
        memcpy(&ver, esc.data, sizeof(ver));
        if (ver.major > 2 ||
            (ver.major == 2 && (ver.minor > 0 || ver.patch >= 9))) {
            device->dby_async_dflp = TRUE;
        }
    }
    A740_INFO("DBY-FB: async direct-flip fence supported=%d (ver=%d.%d.%d)",
              (int)device->dby_async_dflp, ver.major, ver.minor, ver.patch);
    return device->dby_async_dflp;
}

static UINT dby_mpo_chain_len(A740D11Device *device, A740D11Resource *first_res) {
    UINT chain_len = device->base.lastFlipChainLength;
    if (first_res && first_res->base.hKMAllocation != 0u) {
        if (device->base.presentLockInit)
            EnterCriticalSection(&device->base.presentLock);
        BOOL seen = FALSE;
        for (UINT i = 0u; i < device->recent_primary_count; i++) {
            if (device->recent_primary_allocs[i] == first_res->base.hKMAllocation) {
                seen = TRUE;
                break;
            }
        }
        if (!seen && device->recent_primary_count < 4u) {
            device->recent_primary_allocs[device->recent_primary_count++] = first_res->base.hKMAllocation;
        }
        if (device->recent_primary_count > chain_len)
            chain_len = device->recent_primary_count;
        if (device->base.presentLockInit)
            LeaveCriticalSection(&device->base.presentLock);
    }
    return chain_len;
}

static BOOL dby_can_direct_flip_async(A740D11Device *device, A740D11Resource *src) {
    if (!device || !src || !src->base.IsPresentable || !src->base.pResource)
        return FALSE;
    if (!dby_probe_async_dflp(device))
        return FALSE;
    if (device->dby_direct_flip_disabled || device->dby_fb_state <= 0 || device->dby_fb_rot != 1u)
        return FALSE;
    if (!device->base.presentLockInit || !device->base.presentFenceReady ||
        device->base.presentFenceDisabled || !device->base.pPresentFence ||
        !device->base.pCtx4 || !device->base.pCtx1 || !device->base.pDev1)
        return FALSE;
    if (src->base.Width != device->dby_fb_w || src->base.Height != device->dby_fb_h)
        return FALSE;
    if (src->gop_mapped) {
        if (src->gop_offset != 0 || src->gop_pitch != device->dby_fb_w * 4u ||
            (((uintptr_t)src->gop_mapped) & 0xFFFull) != 0u)
            return FALSE;
    } else if (src->vk_memory == VK_NULL_HANDLE || src->vk_image == VK_NULL_HANDLE) {
        return FALSE;
    }
    /* 0x0541: Strict 3+ buffer requirement — 2-buffer swapchains stay synchronous so DWM never
     * overwrites the live scanout buffer. */
    if (dby_mpo_chain_len(device, src) < 3u)
        return FALSE;
    return TRUE;
}

static BOOL dby_gpu_present_primary(A740D11Device *device, A740D11Resource *src,
                                    BOOL single_plane_synced, BOOL async_fence) {
    if (!device || !src || !src->base.IsPresentable || !src->base.pResource)
        return FALSE;
    /* 0x053F/0x0549 (U-C2): Reuse the caller's completed sync for single-plane direct scanout
     * even before lazy gop_mapped initialization so frame 0 never waits twice on GPU sync. */
    const BOOL reuse_sync = single_plane_synced && device->dby_fb_state > 0 &&
        device->base.presentLockInit && device->base.presentFenceReady &&
        !device->base.presentFenceDisabled && device->base.pPresentFence && device->base.pCtx4 &&
        device->base.pCtx1 && device->base.pDev1;
    if (!dby_fb_gpu_init(device))
        return FALSE;

    /* 0x054A (U-C1): Query EROT only on first frame or source dimension change (no periodic polling). */
    if (device->dby_fb_rot == 0u ||
        src->base.Width != device->dby_fb_last_src_w ||
        src->base.Height != device->dby_fb_last_src_h) {
        struct dby_elish_escape_rot rq;
        memset(&rq, 0, sizeof(rq));
        rq.magic = DBY_ELISH_ESCAPE_ROT_MAGIC;
        if (dby_fb_escape(device, &rq, (UINT)sizeof(rq)) && rq.rotation >= 1u && rq.rotation <= 4u)
            device->dby_fb_rot = rq.rotation;
        else if (device->dby_fb_rot == 0u)
            device->dby_fb_rot = 1u;
        device->dby_fb_last_src_w = src->base.Width;
        device->dby_fb_last_src_h = src->base.Height;
    }
    device->dby_fb_frame_cnt++;
    UINT rot = device->dby_fb_rot;

    BOOL use_async = (device->dby_flip_thread != NULL &&
                      device->base.presentFenceReady && !device->base.presentFenceDisabled &&
                      device->base.pPresentFence && device->base.pCtx4) ? TRUE : FALSE;

    /* 0x0518: Zero-copy apps_smmu CB7 direct scanout of DWM's pre-rotated linear 1600x2560 Primary BO,
     * eliminating the redundant 16 MB full-screen GPU blit copy into ELISH_FB_GPU_VA. */
    if (!device->dby_direct_flip_disabled &&
        rot == 1u &&
        src->base.Width == device->dby_fb_w &&
        src->base.Height == device->dby_fb_h &&
        src->vk_memory != VK_NULL_HANDLE &&
        src->vk_image != VK_NULL_HANDLE &&
        device->vk_dev && device->vk_MapMemory && device->vk_GetImageSubresourceLayout) {
        if (!src->gop_mapped) {
            VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u };
            VkSubresourceLayout lay;
            memset(&lay, 0, sizeof(lay));
            device->vk_GetImageSubresourceLayout(device->vk_dev, src->vk_image, &sub, &lay);
            if (lay.offset == 0 && lay.rowPitch == (VkDeviceSize)device->dby_fb_w * 4u) {
                void *mapped = NULL;
                if (device->vk_MapMemory(device->vk_dev, src->vk_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped) {
                    src->gop_mapped = mapped;
                    src->gop_pitch  = (UINT)lay.rowPitch;
                    src->gop_offset = lay.offset;
                }
            }
        }
        if (src->gop_mapped &&
            src->gop_offset == 0 &&
            src->gop_pitch == device->dby_fb_w * 4u &&
            (((uintptr_t)src->gop_mapped) & 0xFFFull) == 0u) {
            UINT64 cpu_va = (UINT64)(uintptr_t)src->gop_mapped;
            UINT64 buf_sz = (UINT64)src->gop_pitch * (UINT64)src->base.Height;
            /* 0x0530: Synchronously wait for GPU rendering to finish and arm DPU CTL_FLUSH
             * BEFORE pfnPresentCb notifies dxgkrnl. Because PrimarySegment==0 (PrimaryAddress==0),
             * dxgkrnl retires the previous front buffer on the very next VSync after pfnPresentCb;
             * async dby_flip_thread let dxgkrnl run 1 frame ahead of DPU, releasing the active
             * scanout BO back to DWM mid-scanout and causing swipe flicker. */
            /* 0x0542: On KMD >= 2.0.6, async_fence uses DPIN (pin+bind only, ZERO DPU register
             * writes in DdiEscape). Hardware SRC0_ADDR + CTL_FLUSH is written ONLY inside
             * VidSch-ordered EgSetVidPnSourceAddressWithMultiPlaneOverlay3 after GPU completion,
             * matching Xiaomi Pad 6S Pro and eliminating DFLP->MPO3 out-of-order flicker. */
            if (async_fence) {
                /* Keep DPIN per-frame: KMD's O(1) cache-hit path snapshots cross-node RenderSeq
                 * into al->DirectFence and automatically re-pins after D3->D0 wake. */
                struct dby_elish_escape_direct_pin dp;
                memset(&dp, 0, sizeof(dp));
                dp.magic    = DBY_ELISH_ESCAPE_DIRECT_PIN_MAGIC;
                dp.width    = device->dby_fb_w;
                dp.height   = device->dby_fb_h;
                dp.pitch    = src->gop_pitch;
                dp.km_alloc = (unsigned int)src->base.hKMAllocation;
                dp.cpu_va   = cpu_va;
                dp.size     = buf_sz;
                if (dby_fb_escape(device, &dp, (UINT)sizeof(dp)) && dp.status != 0u) {
                    device->dby_direct_flip_count++;
                    return TRUE;
                }
                /* 0x0545 (S5): Do NOT permanently kill DirectFlip on a single transient DPIN miss. */
                (void)a740_sync_gpu_paced(device, 0u);
            } else if (reuse_sync || SUCCEEDED(a740_sync_gpu_paced(device, 0u))) {
                struct dby_elish_escape_direct_flip df;
                memset(&df, 0, sizeof(df));
                df.magic  = DBY_ELISH_ESCAPE_DIRECT_FLIP_MAGIC;
                df.width  = device->dby_fb_w;
                df.height = device->dby_fb_h;
                df.pitch  = src->gop_pitch;
                df.flags  = 0u;
                df.cpu_va = cpu_va;
                df.size   = buf_sz;
                if (dby_fb_escape(device, &df, (UINT)sizeof(df)) && df.status != 0u) {
                    InterlockedIncrement((volatile LONG *)&device->dby_direct_flip_count);
                    return TRUE;
                }
                /* 0x0547 (U-H2): Do NOT permanently disable DirectFlip on a single transient DFLP miss. */
            }
        }
    }

    LARGE_INTEGER q0, q1, q2, q3, qf;
    QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&q0);

    if (use_async) {
        if (device->dby_fb_count < 3u) {
            /* With < 3 FB buffers, drain previous flip so fb[back] is free to overwrite */
            WaitForSingleObject(device->dby_flip_idle_ev, 500u);
        } else if (device->dby_flip_space_ev) {
            WaitForSingleObject(device->dby_flip_space_ev, 500u);
        }
    }
    QueryPerformanceCounter(&q3); /* q3 - q0 = VSync flip-wait time; q1 - q3 = actual blit submit time */

    UINT back = (device->dby_fb_count >= 3u && use_async)
        ? (device->dby_fb_next_back % device->dby_fb_count)
        : ((device->dby_fb_count > 1u) ? ((device->dby_fb_front + 1u) % device->dby_fb_count) : 0u);
    A740D11Resource *fb = device->dby_fb_res[back];
    if (!fb || !fb->base.pResource)
        return FALSE;

    DXGI_DDI_ARG_BLT1 blt;
    memset(&blt, 0, sizeof(blt));
    blt.SrcLeft   = 0;
    blt.SrcTop    = 0;
    blt.SrcRight  = (LONG)src->base.Width;
    blt.SrcBottom = (LONG)src->base.Height;
    blt.DstLeft   = 0;
    blt.DstTop    = 0;
    blt.DstRight  = (LONG)device->dby_fb_w;
    blt.DstBottom = (LONG)device->dby_fb_h;
    blt.Rotate    = (DXGI_DDI_MODE_ROTATION)rot;

    if (use_async) {
        UINT64 sig_val = 0ULL;
        HRESULT bhr = E_FAIL;
        if (device->base.presentLockInit)
            EnterCriticalSection(&device->base.presentLock);
        bhr = a740_dxgi_blt_stretch(device, fb, 0u, src, 0u, &blt);
        if (SUCCEEDED(bhr)) {
            sig_val = ++device->base.presentFenceValue;
            bhr = ID3D11DeviceContext4_Signal(device->base.pCtx4, device->base.pPresentFence, sig_val);
            if (SUCCEEDED(bhr)) {
                if (!device->base.pDev1 ||
                    FAILED(DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands(device->base.pDev1))) {
                    ID3D11DeviceContext1_Flush(device->base.pCtx1);
                }
            }
        }
        if (device->base.presentLockInit)
            LeaveCriticalSection(&device->base.presentLock);
        if (FAILED(bhr))
            return FALSE;

        QueryPerformanceCounter(&q1);
        if (device->dby_fb_count >= 3u)
            device->dby_fb_next_back = (back + 1u) % device->dby_fb_count;
        dby_flip_enqueue(device, sig_val, back, FALSE, 0ULL, 0ULL);
        QueryPerformanceCounter(&q2);
    } else {
        if (device->base.presentLockInit)
            EnterCriticalSection(&device->base.presentLock);
        HRESULT bhr = a740_dxgi_blt_stretch(device, fb, 0u, src, 0u, &blt);
        if (device->base.presentLockInit)
            LeaveCriticalSection(&device->base.presentLock);
        if (FAILED(bhr))
            return FALSE;

        QueryPerformanceCounter(&q1);
        /* Flush and wait (~1 ms on Adreno 650) for the rotated GPU blit into fb[back] to finish */
        HRESULT shr = a740_sync_gpu_paced(device, 0u);
        if (FAILED(shr))
            return FALSE;

        QueryPerformanceCounter(&q2);
        if (device->dby_fb_double) {
            struct dby_elish_escape_flip fl;
            memset(&fl, 0, sizeof(fl));
            fl.magic  = DBY_ELISH_ESCAPE_FLIP_MAGIC;
            fl.buffer = back;
            if (dby_fb_escape(device, &fl, (UINT)sizeof(fl)))
                device->dby_fb_front = back;
        }
        QueryPerformanceCounter(&q3);
    }

    if (qf.QuadPart > 0) {
        if (use_async) {
            device->dby_perf_flip_us += (UINT64)((q3.QuadPart - q0.QuadPart) * 1000000LL / qf.QuadPart);
            device->dby_perf_blit_us += (UINT64)((q1.QuadPart - q3.QuadPart) * 1000000LL / qf.QuadPart);
            device->dby_perf_sync_us += (UINT64)((q2.QuadPart - q1.QuadPart) * 1000000LL / qf.QuadPart);
        } else {
            device->dby_perf_blit_us += (UINT64)((q1.QuadPart - q0.QuadPart) * 1000000LL / qf.QuadPart);
            device->dby_perf_sync_us += (UINT64)((q2.QuadPart - q1.QuadPart) * 1000000LL / qf.QuadPart);
            device->dby_perf_flip_us += (UINT64)((q3.QuadPart - q2.QuadPart) * 1000000LL / qf.QuadPart);
        }
        device->dby_perf_frames++;
        if (device->dby_perf_frames >= 120u) {
            UINT n = device->dby_perf_frames;
            A740_WARN("DBY-PERF(n=%u): blit=%llu us sync=%llu us flip=%llu us estd_cpu=%u(%llu us) estd_zc=%ld",
                      n,
                      (unsigned long long)(device->dby_perf_blit_us / n),
                      (unsigned long long)(device->dby_perf_sync_us / n),
                      (unsigned long long)(device->dby_perf_flip_us / n),
                      device->dby_perf_estd_calls,
                      (unsigned long long)(device->dby_perf_estd_calls ? (device->dby_perf_estd_us / device->dby_perf_estd_calls) : 0ULL),
                      (long)device->dby_estd_zc_count);
            device->dby_perf_frames = 0u;
            device->dby_perf_blit_us = 0ULL;
            device->dby_perf_sync_us = 0ULL;
            device->dby_perf_flip_us = 0ULL;
            device->dby_perf_estd_us = 0ULL;
            device->dby_perf_estd_calls = 0u;
        }
    }
    return TRUE;
}

static void dby_gop_present_primary(
    A740D11Device *device,
    A740D11Resource *src,
    const RECT *dirty_rects,
    UINT dirty_count)
{
    if (!device || !src || !src->base.IsPresentable ||
        src->vk_memory == VK_NULL_HANDLE || src->vk_image == VK_NULL_HANDLE ||
        !device->vk_dev || !device->vk_MapMemory || !device->vk_UnmapMemory ||
        !device->vk_GetImageSubresourceLayout ||
        !device->base.pAdapter || !device->base.pAdapter->hRTAdapter.handle ||
        !device->base.KTCallbacks.pfnEscapeCb)
        return;

    BOOL first_present = (src->gop_mapped == NULL) ? TRUE : FALSE;
    if (!src->gop_mapped) {
        VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u };
        VkSubresourceLayout layout;
        memset(&layout, 0, sizeof(layout));
        device->vk_GetImageSubresourceLayout(device->vk_dev, src->vk_image, &sub, &layout);
        src->gop_pitch = (layout.rowPitch >= (VkDeviceSize)src->base.Width * 4u)
            ? (unsigned int)layout.rowPitch : (src->base.Width * 4u);
        src->gop_offset = layout.offset;

        void *mapped = NULL;
        if (device->vk_MapMemory(device->vk_dev, src->vk_memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS || !mapped)
            return;
        src->gop_mapped = mapped;
    }

    UINT y0 = 0u;
    UINT y1 = src->base.Height;
    if (!first_present && dirty_count > 0u && dirty_rects != NULL) {
        UINT min_y = src->base.Height;
        UINT max_y = 0u;
        for (UINT i = 0u; i < dirty_count; i++) {
            LONG t = dirty_rects[i].top;
            LONG b = dirty_rects[i].bottom;
            if (b <= t)
                continue;
            if (t < 0) t = 0;
            if ((UINT)b > src->base.Height) b = (LONG)src->base.Height;
            if ((UINT)t < min_y) min_y = (UINT)t;
            if ((UINT)b > max_y) max_y = (UINT)b;
        }
        if (min_y >= max_y)
            return;
        y0 = min_y;
        y1 = max_y;
    }

    struct dby_elish_escape_present ep;
    memset(&ep, 0, sizeof(ep));
    ep.magic  = DBY_ELISH_ESCAPE_PRESENT_MAGIC;
    ep.width  = src->base.Width;
    ep.height = y1;
    ep.pitch  = src->gop_pitch;
    ep.flags  = (src->base.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                 src->base.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ? 1u : 0u;
    if (y0 > 0u || y1 < src->base.Height) {
        ep.flags   |= 2u; /* ELISH_ESCAPE_PRESENT_ROWS: copy [reserved, height) only */
        ep.reserved = y0;
    }
    ep.pixels = (unsigned long long)(uintptr_t)((const unsigned char *)src->gop_mapped + (size_t)src->gop_offset);

    D3DDDICB_ESCAPE cb;
    memset(&cb, 0, sizeof(cb));
    cb.hDevice               = device->base.hRTDevice.handle;
    cb.pPrivateDriverData    = &ep;
    cb.PrivateDriverDataSize = sizeof(ep);
    (void)device->base.KTCallbacks.pfnEscapeCb(device->base.pAdapter->hRTAdapter.handle, &cb);
}

/* 0x055A: app -> compositor handoff.  After pfnPresentCb accepted this presentable surface, tell
 * the KMD which allocation was handed to DWM: it stamps PresentedDwmSubmitSeq = g_DwmSubmitSeq
 * and RedirectedActive = 1, so this process's next WAIT_SCANOUT_IDLE (which Edge-on-GPU does send,
 * ~60/s, confirmed by g_WaitScanCallerNonDwm in 0x0559) enters EgWaitDwmComposeIdle (1.2).
 * KMD skips DWM's own presents (EgProcCurrentIsCompositor).  The escape is only a few hundred
 * bytes / no waiting; fire-and-forget, return value ignored. */
#ifndef TOPAZGPU_NR_MARK_REDIRECTED
#define TOPAZGPU_NR_MARK_REDIRECTED 0x1009u
#endif
static void a740_send_mark_redirected(A740D11Device *device, uint32_t alloc) {
    if (!device || alloc == 0u || !device->base.pAdapter ||
        !device->base.pAdapter->hRTAdapter.handle ||
        !device->base.KTCallbacks.pfnEscapeCb)
        return;
    struct { uint32_t handle; uint32_t reserved; } req = { alloc, 0u };
    struct topazgpu_escape esc;
    memset(&esc, 0, sizeof(esc));
    esc.magic = TOPAZGPU_ESC_MAGIC;
    esc.nr    = TOPAZGPU_NR_MARK_REDIRECTED;
    esc.size  = (uint32_t)sizeof(req);
    memcpy(esc.data, &req, sizeof(req));
    D3DDDICB_ESCAPE cb;
    memset(&cb, 0, sizeof(cb));
    cb.hDevice               = device->base.hRTDevice.handle;
    cb.pPrivateDriverData    = &esc;
    cb.PrivateDriverDataSize = sizeof(esc);
    (void)device->base.KTCallbacks.pfnEscapeCb(device->base.pAdapter->hRTAdapter.handle, &cb);
}

/* =========================================================================
 * DXGI Present / Present1
 * ========================================================================= */
static HRESULT a740_dxgi_present_common(
    const DXGI_DDI_ARG_PRESENT *pArgs,
    BOOLEAN optimize_for_composition,
    const RECT *dirty_rects,
    UINT dirty_count)
{
    if (!pArgs || !pArgs->hDevice) {
        A740_ERR("Present: E_INVALIDARG (pArgs=%p)", (const void *)pArgs);
        return E_INVALIDARG;
    }

    A740D11Device *device   = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    A740D11Resource *src    = (A740D11Resource *)(uintptr_t)pArgs->hSurfaceToPresent;
    A740D11Resource *dst    = (A740D11Resource *)(uintptr_t)pArgs->hDstResource;
    A740_INFO("Present: src=%p(alloc=0x%x %ux%u) dst=%p(alloc=0x%x) fl=0x%x int=%u cb=%p",
              (void *)src, src ? (unsigned)src->base.hKMAllocation : 0u,
              src ? src->base.Width : 0u, src ? src->base.Height : 0u,
              (void *)dst, dst ? (unsigned)dst->base.hKMAllocation : 0u,
              (unsigned)pArgs->Flags.Value, (unsigned)pArgs->FlipInterval,
              (void *)device->base.pfnPresentCb);
    if (!src || src->base.hKMAllocation == 0) {
        A740_WARN("Present: source has no KM allocation (src=%p)", (void *)src);
        return S_OK;
    }

    InterlockedIncrement(&device->base.presentInFlight);

    /* Bounded CPU/GPU run-ahead pacing:
     * - Multi-buffer FLIP/primary chains (detected via RotateResourceIdentities OR distinct
     *   primary allocations rotated directly via Present1/PresentMPO, such as DWM's 3-buffer
     *   swapchain): run ahead up to min(chainLen - 1, TRITON_PRESENT_MAX_AHEAD - 1)
     *   (KMD DispScanoutWork / ring FIFO wait on Bo->LastFence, so never scans out an unfinished frame).
     * - Legacy BitBlt DISCARD/SEQUENTIAL (!IsPresentable): run ahead 1 frame (KMD EngThread::Blt waits
     *   on HwWaitFenceEx(Bo->LastFence) before reading pixels, letting CPU record frame N+1 while GPU
     *   finishes frame N). */
    UINT run_ahead = 0u;
    UINT chain_len = device->base.lastFlipChainLength;
    if (src->base.IsPresentable && src->base.hKMAllocation != 0u) {
        if (device->base.presentLockInit)
            EnterCriticalSection(&device->base.presentLock);
        BOOL seen = FALSE;
        for (UINT i = 0u; i < device->recent_primary_count; i++) {
            if (device->recent_primary_allocs[i] == src->base.hKMAllocation) {
                seen = TRUE;
                break;
            }
        }
        if (!seen && device->recent_primary_count < 4u) {
            device->recent_primary_allocs[device->recent_primary_count++] = src->base.hKMAllocation;
        }
        if (device->recent_primary_count > chain_len)
            chain_len = device->recent_primary_count;
        if (device->base.presentLockInit)
            LeaveCriticalSection(&device->base.presentLock);
    }
    if (chain_len >= 2u) {
        run_ahead = chain_len - 1u;
        if (run_ahead > TRITON_PRESENT_MAX_AHEAD - 1u)
            run_ahead = TRITON_PRESENT_MAX_AHEAD - 1u;
    } else if (!src->base.IsPresentable) {
        run_ahead = 1u;
    }
    if (run_ahead != device->base.lastPaceDepthLogged) {
        device->base.lastPaceDepthLogged = run_ahead;
        A740_INFO("Present pacing depth=%u (chain=%u prim=%d)",
                  run_ahead, chain_len, src->base.IsPresentable ? 1 : 0);
    }

    /* DBY-W09 Phase 5 (0x0530): Present/arm DPU CTL_FLUSH BEFORE pfnPresentCb so GPU work is
     * 100% finished and hardware DPU is armed for the exact next VSync before dxgkrnl tracks
     * the flip, preventing dxgkrnl from releasing the active scanout BO back to DWM early. */
    HRESULT hr = S_OK;
    /* 0x0533: With DirectFlip=1 in KMD, DXGI marks windowed/borderless FlipModel app swapchains
     * with pPrimaryDesc != NULL and DXGI_DDI_PRIMARY_OPTIONAL (0x1). Their Present1 calls only
     * hand frames to DWM for composition and must NEVER directly flip the hardware DPU via
     * ELISH_EFLP (otherwise apps race with DWM's ELISH_DFLP and flash unrotated portrait frames).
     * Only non-optional primaries (DWM Present1 fallback or true FSE) drive scanout here; DWM
     * itself scans out promoted DirectFlip/MPO planes via a740_dxgi_present_mpo/mpo1. */
    BOOL is_primary_present = (src->base.IsPresentable &&
                               !src->is_optional_primary &&
                               dst == NULL &&
                               src->vk_memory != VK_NULL_HANDLE) ? TRUE : FALSE;
    if (is_primary_present) {
        if (!dby_gpu_present_primary(device, src, FALSE, FALSE)) {
            hr = a740_sync_gpu_paced(device, 0u);
            if (SUCCEEDED(hr))
                dby_gop_present_primary(device, src, dirty_rects, dirty_count);
        }
    } else {
        hr = a740_sync_gpu_paced(device, run_ahead);
    }
    /* 0x055I (R3): For redirected app surfaces, drain DXVK's submission queue into KMD
     * AND publish MARK_REDIRECTED (causal watermark + DWM baseline) BEFORE pfnPresentCb
     * wakes DWM, closing both the Node 2/Node 0 race and the baseline=K false-timeout window. */
    if (SUCCEEDED(hr) && !is_primary_present &&
        src->base.IsPresentable && src->base.hKMAllocation != 0u) {
        if (run_ahead != 0u && device->base.pDev1)
            (void)DXVK_IDXGIVkInteropDevice1_SyncSubmissionQueue(device->base.pDev1);
        a740_send_mark_redirected(device, (uint32_t)src->base.hKMAllocation);
    }
    if (SUCCEEDED(hr) && device->base.pfnPresentCb) {
        if (device->base.presentLockInit)
            EnterCriticalSection(&device->base.kmCtxLock);
        hr = a740_ensure_km_context_locked(device);
        if (SUCCEEDED(hr)) {
            DXGIDDICB_PRESENT cb = {0};
            cb.hSrcAllocation          = src->base.hKMAllocation;
            cb.hDstAllocation          = dst ? dst->base.hKMAllocation : 0; /* Supports DWM Blt-Present! */
            cb.pDXGIContext            = pArgs->pDXGIContext;
            cb.hContext                = device->base.hKMContext;
            cb.bOptimizeForComposition = optimize_for_composition;
            hr = device->base.pfnPresentCb(device->base.hRTDevice.handle, &cb);
            if (hr != S_OK && SUCCEEDED(hr)) {
                A740_WARN("PresentCb returned status hr=0x%08lx src=0x%x dst=0x%x fl=0x%x",
                          (unsigned long)hr, (unsigned)cb.hSrcAllocation,
                          (unsigned)cb.hDstAllocation, (unsigned)pArgs->Flags.Value);
            } else if (SUCCEEDED(hr)) {
                A740_INFO("PresentCb -> S_OK (src=0x%x dst=0x%x)",
                          (unsigned)cb.hSrcAllocation, (unsigned)cb.hDstAllocation);
            }
        }
        if (device->base.presentLockInit)
            LeaveCriticalSection(&device->base.kmCtxLock);
    }

    InterlockedDecrement(&device->base.presentInFlight);

    if (FAILED(hr)) {
        A740_ERR("Present failed: hr=0x%08lx src=0x%x dst=0x%x fl=0x%x",
                 (unsigned long)hr, (unsigned)src->base.hKMAllocation,
                 dst ? (unsigned)dst->base.hKMAllocation : 0u,
                 (unsigned)pArgs->Flags.Value);
        if (hr == D3DDDIERR_DEVICEREMOVED ||
            hr == (HRESULT)0x887A0005L /* DXGI_ERROR_DEVICE_REMOVED */ ||
            hr == (HRESULT)0x887A0007L /* DXGI_ERROR_DEVICE_RESET */ ||
            hr == (HRESULT)0xC00002B6L /* STATUS_DEVICE_REMOVED */) {
            device->base.presentFenceDisabled = TRUE;
            tritonSetError(&device->base, D3DDDIERR_DEVICEREMOVED);
            return D3DDDIERR_DEVICEREMOVED;
        }
        return hr;
    }

    device->estd_present_seq++;

    if (device->retired_count > 0u)
        a740_reap_retired_vk(device, FALSE);

    tritonPerformAmortizedProcessing(&device->base);
    return hr;
}

HRESULT APIENTRY a740_dxgi_present(DXGI_DDI_ARG_PRESENT *pArgs) {
    return a740_dxgi_present_common(pArgs, FALSE, NULL, 0u);
}

/* =========================================================================
 * DXGI 1.3+ Present1 (WDDM 1.3 / 2.0 / 2.1 / 2.2 / 2.3 swapchains)
 * Note: DXGI forwards DirtyRects to dxgkrnl via pArgs->pDXGIContext; we also
 * flag bOptimizeForComposition when dirty rects are supplied.
 * ========================================================================= */
HRESULT APIENTRY a740_dxgi_present1(DXGI_DDI_ARG_PRESENT1 *pArgs) {
    if (!pArgs || !pArgs->hDevice) {
        A740_ERR("Present1: E_INVALIDARG (pArgs=%p)", (void *)pArgs);
        return E_INVALIDARG;
    }
    A740_INFO("Present1: count=%u dst=%p fl=0x%x int=%u dirty=%u",
              pArgs->SurfacesToPresent, (void *)(uintptr_t)pArgs->hDstResource,
              (unsigned)pArgs->Flags.Value, (unsigned)pArgs->FlipInterval,
              pArgs->DirtyRects);
    if (!pArgs->phSurfacesToPresent || pArgs->SurfacesToPresent == 0u)
        return S_OK;

    DXGI_DDI_ARG_PRESENT p0 = {0};
    p0.hDevice             = pArgs->hDevice;
    p0.hSurfaceToPresent   = pArgs->phSurfacesToPresent[0].hSurface;
    p0.SrcSubResourceIndex = pArgs->phSurfacesToPresent[0].SubResourceIndex;
    p0.hDstResource        = pArgs->hDstResource;
    p0.DstSubResourceIndex = pArgs->DstSubResourceIndex;
    p0.pDXGIContext        = pArgs->pDXGIContext;
    p0.Flags               = pArgs->Flags;
    p0.FlipInterval        = pArgs->FlipInterval;
    return a740_dxgi_present_common(&p0, (pArgs->DirtyRects > 0u && pArgs->pDirtyRects != NULL) ? TRUE : FALSE, pArgs->pDirtyRects, pArgs->DirtyRects);
}

/* =========================================================================
 * GPU Shader Stretch / Format-Convert Blit (using precompiled SM5 tritonBlitShaders)
 * ========================================================================= */
static DXGI_FORMAT a740_make_view_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:     return DXGI_FORMAT_B8G8R8X8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:                                return fmt;
    }
}

extern void tritonDxbcComputeHash(const void *pvData, uint32_t cbData, uint8_t pabDigest[16]);

static bool a740_ensure_blit_rig_locked(A740D11Device *device) {
    if (device->base.pBlitVS && device->base.pBlitPS &&
        device->base.pBlitSampler && device->base.pBlitCB)
        return true;
    if (device->base.blitInitFailed)
        return false;

    HRESULT hr = ID3D11Device1_CreateVertexShader(
        device->base.pDev1, g_tritonBlitVS, sizeof(g_tritonBlitVS), NULL, &device->base.pBlitVS);
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device1_CreatePixelShader(
            device->base.pDev1, g_tritonBlitPS, sizeof(g_tritonBlitPS), NULL, &device->base.pBlitPS);
    }
    if (SUCCEEDED(hr) && sizeof(g_tritonBlitPS) > 628u &&
        g_tritonBlitPS[624] == 0x46 && g_tritonBlitPS[625] == 0x10 && g_tritonBlitPS[626] == 0x10) {
        /* Synthesize UV-swapped PS (v1.yxxx) for hardware 90/270 degree rotated Blt1 */
        BYTE ps_rot[sizeof(g_tritonBlitPS)];
        memcpy(ps_rot, g_tritonBlitPS, sizeof(ps_rot));
        ps_rot[624] = 0x16; /* swizzle .yxxx instead of .xyxx */
        tritonDxbcComputeHash(ps_rot + 20, (uint32_t)(sizeof(ps_rot) - 20), ps_rot + 4);
        if (FAILED(ID3D11Device1_CreatePixelShader(
                device->base.pDev1, ps_rot, sizeof(ps_rot), NULL, &device->pBlitPSRot))) {
            device->pBlitPSRot = NULL;
        }
    }
    if (SUCCEEDED(hr)) {
        D3D11_SAMPLER_DESC sd = {0};
        sd.Filter         = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW       = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD         = D3D11_FLOAT32_MAX;
        hr = ID3D11Device1_CreateSamplerState(device->base.pDev1, &sd, &device->base.pBlitSampler);
    }
    if (SUCCEEDED(hr)) {
        D3D11_BUFFER_DESC bd = {0};
        bd.ByteWidth      = 16;
        bd.Usage          = D3D11_USAGE_DEFAULT;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        hr = ID3D11Device1_CreateBuffer(device->base.pDev1, &bd, NULL, &device->base.pBlitCB);
    }

    if (FAILED(hr)) {
        A740_ERR("Blt: failed to initialize GPU stretch/convert blit rig hr=0x%08lx", (unsigned long)hr);
        if (device->base.pBlitVS)      { ID3D11VertexShader_Release(device->base.pBlitVS);      device->base.pBlitVS = NULL; }
        if (device->base.pBlitPS)      { ID3D11PixelShader_Release(device->base.pBlitPS);       device->base.pBlitPS = NULL; }
        if (device->pBlitPSRot)        { ID3D11PixelShader_Release(device->pBlitPSRot);         device->pBlitPSRot = NULL; }
        if (device->base.pBlitSampler) { ID3D11SamplerState_Release(device->base.pBlitSampler); device->base.pBlitSampler = NULL; }
        if (device->base.pBlitCB)      { ID3D11Buffer_Release(device->base.pBlitCB);            device->base.pBlitCB = NULL; }
        device->base.blitInitFailed = TRUE;
        return false;
    }
    return true;
}

void a740_dxgi_clear_blit_view_cache_locked(A740D11Device *device) {
    if (!device)
        return;
    for (UINT i = 0u; i < A740_BLIT_VIEW_CACHE_SIZE; i++) {
        if (device->blit_srv_cache[i].srv) {
            ID3D11ShaderResourceView_Release(device->blit_srv_cache[i].srv);
            device->blit_srv_cache[i].srv = NULL;
        }
        device->blit_srv_cache[i].pResource = NULL;
        if (device->blit_rtv_cache[i].rtv) {
            ID3D11RenderTargetView_Release(device->blit_rtv_cache[i].rtv);
            device->blit_rtv_cache[i].rtv = NULL;
        }
        device->blit_rtv_cache[i].pResource = NULL;
    }
    device->blit_srv_cursor = 0u;
    device->blit_rtv_cursor = 0u;
}

void a740_dxgi_evict_resource_cache(A740D11Device *device, ID3D11Resource *pResource, D3DKMT_HANDLE hKMAllocation) {
    if (!device || (!pResource && hKMAllocation == 0u))
        return;

    ID3D11ShaderResourceView *drop_srvs[A740_BLIT_VIEW_CACHE_SIZE] = {0};
    ID3D11RenderTargetView   *drop_rtvs[A740_BLIT_VIEW_CACHE_SIZE] = {0};
    UINT drop_srv_n = 0u;
    UINT drop_rtv_n = 0u;

    if (device->base.presentLockInit)
        EnterCriticalSection(&device->base.presentLock);

    if (pResource) {
        for (UINT i = 0u; i < A740_BLIT_VIEW_CACHE_SIZE; i++) {
            if (device->blit_srv_cache[i].pResource == pResource) {
                drop_srvs[drop_srv_n++] = device->blit_srv_cache[i].srv;
                device->blit_srv_cache[i].srv = NULL;
                device->blit_srv_cache[i].pResource = NULL;
            }
            if (device->blit_rtv_cache[i].pResource == pResource) {
                drop_rtvs[drop_rtv_n++] = device->blit_rtv_cache[i].rtv;
                device->blit_rtv_cache[i].rtv = NULL;
                device->blit_rtv_cache[i].pResource = NULL;
            }
        }
    }

    if (hKMAllocation != 0u && device->recent_primary_count > 0u) {
        for (UINT i = 0u; i < device->recent_primary_count; ) {
            if (device->recent_primary_allocs[i] == hKMAllocation) {
                device->recent_primary_allocs[i] = device->recent_primary_allocs[--device->recent_primary_count];
                device->recent_primary_allocs[device->recent_primary_count] = 0u;
            } else {
                i++;
            }
        }
    }

    if (device->base.presentLockInit)
        LeaveCriticalSection(&device->base.presentLock);

    for (UINT i = 0u; i < drop_srv_n; i++) {
        if (drop_srvs[i])
            ID3D11ShaderResourceView_Release(drop_srvs[i]);
    }
    for (UINT i = 0u; i < drop_rtv_n; i++) {
        if (drop_rtvs[i])
            ID3D11RenderTargetView_Release(drop_rtvs[i]);
    }
}

static ID3D11ShaderResourceView *a740_blit_get_srv_locked(
    A740D11Device *device,
    ID3D11Resource *pResource,
    DXGI_FORMAT fmt,
    UINT mip,
    UINT arr,
    UINT is_array)
{
    for (UINT i = 0u; i < A740_BLIT_VIEW_CACHE_SIZE; i++) {
        A740BlitSrvCacheEntry *e = &device->blit_srv_cache[i];
        if (e->pResource == pResource && e->srv &&
            e->format == fmt && e->mip == mip &&
            e->array_slice == arr && e->is_array == is_array) {
            return e->srv;
        }
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {0};
    srvd.Format = fmt;
    if (is_array) {
        srvd.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srvd.Texture2DArray.MostDetailedMip = mip;
        srvd.Texture2DArray.MipLevels       = 1;
        srvd.Texture2DArray.FirstArraySlice = arr;
        srvd.Texture2DArray.ArraySize       = 1;
    } else {
        srvd.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvd.Texture2D.MostDetailedMip = mip;
        srvd.Texture2D.MipLevels       = 1;
    }

    ID3D11ShaderResourceView *srv = NULL;
    HRESULT hr = ID3D11Device1_CreateShaderResourceView(device->base.pDev1, pResource, &srvd, &srv);
    if (FAILED(hr) || !srv)
        return NULL;

    UINT slot = (device->blit_srv_cursor++) % A740_BLIT_VIEW_CACHE_SIZE;
    A740BlitSrvCacheEntry *e = &device->blit_srv_cache[slot];
    if (e->srv)
        ID3D11ShaderResourceView_Release(e->srv);
    e->pResource   = pResource;
    e->format      = fmt;
    e->mip         = mip;
    e->array_slice = arr;
    e->is_array    = is_array;
    e->srv         = srv;
    return srv;
}

static ID3D11RenderTargetView *a740_blit_get_rtv_locked(
    A740D11Device *device,
    ID3D11Resource *pResource,
    DXGI_FORMAT fmt,
    UINT mip,
    UINT arr,
    UINT is_array)
{
    for (UINT i = 0u; i < A740_BLIT_VIEW_CACHE_SIZE; i++) {
        A740BlitRtvCacheEntry *e = &device->blit_rtv_cache[i];
        if (e->pResource == pResource && e->rtv &&
            e->format == fmt && e->mip == mip &&
            e->array_slice == arr && e->is_array == is_array) {
            return e->rtv;
        }
    }

    D3D11_RENDER_TARGET_VIEW_DESC rtvd = {0};
    rtvd.Format = fmt;
    if (is_array) {
        rtvd.ViewDimension                  = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rtvd.Texture2DArray.MipSlice        = mip;
        rtvd.Texture2DArray.FirstArraySlice = arr;
        rtvd.Texture2DArray.ArraySize       = 1;
    } else {
        rtvd.ViewDimension      = D3D11_RTV_DIMENSION_TEXTURE2D;
        rtvd.Texture2D.MipSlice = mip;
    }

    ID3D11RenderTargetView *rtv = NULL;
    HRESULT hr = ID3D11Device1_CreateRenderTargetView(device->base.pDev1, pResource, &rtvd, &rtv);
    if (FAILED(hr) || !rtv)
        return NULL;

    UINT slot = (device->blit_rtv_cursor++) % A740_BLIT_VIEW_CACHE_SIZE;
    A740BlitRtvCacheEntry *e = &device->blit_rtv_cache[slot];
    if (e->rtv)
        ID3D11RenderTargetView_Release(e->rtv);
    e->pResource   = pResource;
    e->format      = fmt;
    e->mip         = mip;
    e->array_slice = arr;
    e->is_array    = is_array;
    e->rtv         = rtv;
    return rtv;
}

static HRESULT a740_dxgi_blt_stretch(
    A740D11Device *device,
    A740D11Resource *dst, UINT dst_sub,
    A740D11Resource *src, UINT src_sub,
    const DXGI_DDI_ARG_BLT1 *pArgs)
{
    if (!a740_ensure_blit_rig_locked(device))
        return E_FAIL;

    UINT src_mip = src->base.MipLevels ? (src_sub % src->base.MipLevels) : 0u;
    UINT src_arr = src->base.MipLevels ? (src_sub / src->base.MipLevels) : 0u;
    UINT dst_mip = dst->base.MipLevels ? (dst_sub % dst->base.MipLevels) : 0u;
    UINT dst_arr = dst->base.MipLevels ? (dst_sub / dst->base.MipLevels) : 0u;

    UINT src_w = src->base.Width  >> src_mip; if (!src_w) src_w = 1;
    UINT src_h = src->base.Height >> src_mip; if (!src_h) src_h = 1;

    DXGI_FORMAT src_fmt = a740_make_view_format(src->base.Format);
    DXGI_FORMAT dst_fmt = a740_make_view_format(dst->base.Format);

    ID3D11ShaderResourceView *srv = a740_blit_get_srv_locked(
        device, src->base.pResource, src_fmt, src_mip, src_arr, (src->base.ArraySize > 1u) ? 1u : 0u);
    if (!srv)
        return E_FAIL;
    ID3D11RenderTargetView *rtv = a740_blit_get_rtv_locked(
        device, dst->base.pResource, dst_fmt, dst_mip, dst_arr, (dst->base.ArraySize > 1u) ? 1u : 0u);
    if (!rtv)
        return E_FAIL;

    ID3D11DeviceContext1 *ctx = device->base.pCtx1;

    /* Save full pipeline state so app/DWM rendering state is completely undisturbed */
    ID3D11VertexShader *old_vs = NULL;   ID3D11PixelShader *old_ps = NULL;
    ID3D11GeometryShader *old_gs = NULL; ID3D11HullShader *old_hs = NULL;
    ID3D11DomainShader *old_ds = NULL;   ID3D11InputLayout *old_il = NULL;
    ID3D11RenderTargetView *old_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {0};
    ID3D11DepthStencilView *old_dsv = NULL;
    ID3D11ShaderResourceView *old_srv0 = NULL;
    ID3D11SamplerState *old_smp0 = NULL;
    ID3D11Buffer *old_cb0 = NULL;
    UINT old_cb0_first = 0, old_cb0_num = 4096;
    ID3D11BlendState *old_bs = NULL; FLOAT old_bf[4] = {0}; UINT old_sm = 0xFFFFFFFFu;
    ID3D11DepthStencilState *old_dss = NULL; UINT old_sref = 0;
    ID3D11RasterizerState *old_rs = NULL;
    D3D11_PRIMITIVE_TOPOLOGY old_topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    D3D11_VIEWPORT old_vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    UINT old_vp_cnt = ARRAY_SIZE(old_vps);

    ID3D11DeviceContext1_VSGetShader(ctx, &old_vs, NULL, NULL);
    ID3D11DeviceContext1_PSGetShader(ctx, &old_ps, NULL, NULL);
    ID3D11DeviceContext1_GSGetShader(ctx, &old_gs, NULL, NULL);
    ID3D11DeviceContext1_HSGetShader(ctx, &old_hs, NULL, NULL);
    ID3D11DeviceContext1_DSGetShader(ctx, &old_ds, NULL, NULL);
    ID3D11DeviceContext1_IAGetInputLayout(ctx, &old_il);
    ID3D11DeviceContext1_IAGetPrimitiveTopology(ctx, &old_topo);
    ID3D11DeviceContext1_OMGetRenderTargets(ctx, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, old_rtvs, &old_dsv);
    ID3D11DeviceContext1_OMGetBlendState(ctx, &old_bs, old_bf, &old_sm);
    ID3D11DeviceContext1_OMGetDepthStencilState(ctx, &old_dss, &old_sref);
    ID3D11DeviceContext1_RSGetState(ctx, &old_rs);
    ID3D11DeviceContext1_RSGetViewports(ctx, &old_vp_cnt, old_vps);
    ID3D11DeviceContext1_PSGetShaderResources(ctx, 0, 1, &old_srv0);
    ID3D11DeviceContext1_PSGetSamplers(ctx, 0, 1, &old_smp0);
    ID3D11DeviceContext1_PSGetConstantBuffers1(ctx, 0, 1, &old_cb0, &old_cb0_first, &old_cb0_num);

    float u0 = (float)pArgs->SrcLeft   / (float)src_w;
    float v0 = (float)pArgs->SrcTop    / (float)src_h;
    float u1 = (float)pArgs->SrcRight  / (float)src_w;
    float v1 = (float)pArgs->SrcBottom / (float)src_h;
    float du = u1 - u0;
    float dv = v1 - v0;
    float st[4];
    ID3D11PixelShader *use_ps = device->base.pBlitPS;
    switch (pArgs->Rotate) {
        case DXGI_DDI_MODE_ROTATION_ROTATE90:
            if (device->pBlitPSRot) {
                use_ps = device->pBlitPSRot;
                st[0] = du; st[1] = -dv; st[2] = u0; st[3] = v1;
            } else {
                st[0] = du; st[1] = dv; st[2] = u0; st[3] = v0;
            }
            break;
        case DXGI_DDI_MODE_ROTATION_ROTATE180:
            st[0] = -du; st[1] = -dv; st[2] = u1; st[3] = v1;
            break;
        case DXGI_DDI_MODE_ROTATION_ROTATE270:
            if (device->pBlitPSRot) {
                use_ps = device->pBlitPSRot;
                st[0] = -du; st[1] = dv; st[2] = u1; st[3] = v0;
            } else {
                st[0] = du; st[1] = dv; st[2] = u0; st[3] = v0;
            }
            break;
        default:
            st[0] = du; st[1] = dv; st[2] = u0; st[3] = v0;
            break;
    }
    ID3D11DeviceContext1_UpdateSubresource(ctx, (ID3D11Resource *)device->base.pBlitCB, 0, NULL, st, 0, 0);

    D3D11_VIEWPORT vp = {
        .TopLeftX = (float)pArgs->DstLeft,
        .TopLeftY = (float)pArgs->DstTop,
        .Width    = (float)(pArgs->DstRight  - pArgs->DstLeft),
        .Height   = (float)(pArgs->DstBottom - pArgs->DstTop),
        .MinDepth = 0.0f,
        .MaxDepth = 1.0f,
    };

    ID3D11DeviceContext1_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext1_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext1_OMSetDepthStencilState(ctx, NULL, 0);
    ID3D11DeviceContext1_RSSetState(ctx, NULL);
    ID3D11DeviceContext1_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext1_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext1_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext1_VSSetShader(ctx, device->base.pBlitVS, NULL, 0);
    ID3D11DeviceContext1_PSSetShader(ctx, use_ps, NULL, 0);
    ID3D11DeviceContext1_GSSetShader(ctx, NULL, NULL, 0);
    ID3D11DeviceContext1_HSSetShader(ctx, NULL, NULL, 0);
    ID3D11DeviceContext1_DSSetShader(ctx, NULL, NULL, 0);
    ID3D11DeviceContext1_PSSetShaderResources(ctx, 0, 1, &srv);
    ID3D11DeviceContext1_PSSetSamplers(ctx, 0, 1, &device->base.pBlitSampler);
    ID3D11DeviceContext1_PSSetConstantBuffers(ctx, 0, 1, &device->base.pBlitCB);
    ID3D11DeviceContext1_Draw(ctx, 3, 0);

    /* Unbind our temporary SRV before restoring caller state */
    ID3D11ShaderResourceView *null_srv = NULL;
    ID3D11DeviceContext1_PSSetShaderResources(ctx, 0, 1, &null_srv);

    /* Restore caller state */
    ID3D11DeviceContext1_PSSetConstantBuffers1(ctx, 0, 1, &old_cb0, &old_cb0_first, &old_cb0_num);
    ID3D11DeviceContext1_PSSetSamplers(ctx, 0, 1, &old_smp0);
    ID3D11DeviceContext1_PSSetShaderResources(ctx, 0, 1, &old_srv0);
    ID3D11DeviceContext1_RSSetViewports(ctx, old_vp_cnt, old_vps);
    ID3D11DeviceContext1_RSSetState(ctx, old_rs);
    ID3D11DeviceContext1_OMSetDepthStencilState(ctx, old_dss, old_sref);
    ID3D11DeviceContext1_OMSetBlendState(ctx, old_bs, old_bf, old_sm);
    ID3D11DeviceContext1_OMSetRenderTargets(ctx, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, old_rtvs, old_dsv);
    ID3D11DeviceContext1_IASetPrimitiveTopology(ctx, old_topo);
    ID3D11DeviceContext1_IASetInputLayout(ctx, old_il);
    ID3D11DeviceContext1_DSSetShader(ctx, old_ds, NULL, 0);
    ID3D11DeviceContext1_HSSetShader(ctx, old_hs, NULL, 0);
    ID3D11DeviceContext1_GSSetShader(ctx, old_gs, NULL, 0);
    ID3D11DeviceContext1_PSSetShader(ctx, old_ps, NULL, 0);
    ID3D11DeviceContext1_VSSetShader(ctx, old_vs, NULL, 0);

    if (old_cb0)  ID3D11Buffer_Release(old_cb0);
    if (old_smp0) ID3D11SamplerState_Release(old_smp0);
    if (old_srv0) ID3D11ShaderResourceView_Release(old_srv0);
    if (old_rs)   ID3D11RasterizerState_Release(old_rs);
    if (old_dss)  ID3D11DepthStencilState_Release(old_dss);
    if (old_bs)   ID3D11BlendState_Release(old_bs);
    if (old_dsv)  ID3D11DepthStencilView_Release(old_dsv);
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++) {
        if (old_rtvs[i]) ID3D11RenderTargetView_Release(old_rtvs[i]);
    }
    if (old_il) ID3D11InputLayout_Release(old_il);
    if (old_ds) ID3D11DomainShader_Release(old_ds);
    if (old_hs) ID3D11HullShader_Release(old_hs);
    if (old_gs) ID3D11GeometryShader_Release(old_gs);
    if (old_ps) ID3D11PixelShader_Release(old_ps);
    if (old_vs) ID3D11VertexShader_Release(old_vs);

    return S_OK;
}

HRESULT APIENTRY a740_dxgi_blt1(DXGI_DDI_ARG_BLT1 *pArgs) {
    if (!pArgs || !pArgs->hDevice || !pArgs->hDstResource || !pArgs->hSrcResource) {
        A740_ERR("Blt1: E_INVALIDARG (pArgs=%p)", (void *)pArgs);
        return E_INVALIDARG;
    }

    A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    A740D11Resource *dst  = (A740D11Resource *)(uintptr_t)pArgs->hDstResource;
    A740D11Resource *src  = (A740D11Resource *)(uintptr_t)pArgs->hSrcResource;
    A740_INFO("Blt1: src=%p(%ux%u fmt=%u) dst=%p(%ux%u fmt=%u) fl=0x%x",
              (void *)src, src->base.Width, src->base.Height, (unsigned)src->base.Format,
              (void *)dst, dst->base.Width, dst->base.Height, (unsigned)dst->base.Format,
              (unsigned)pArgs->Flags.Value);
    if (device->wsi_shell_mode || !dst->base.pResource || !src->base.pResource) {
        A740_ERR("Blt1: missing pResource (shell=%d src=%p dst=%p)",
                 device->wsi_shell_mode ? 1 : 0,
                 (void *)src->base.pResource, (void *)dst->base.pResource);
        return E_INVALIDARG;
    }

    InterlockedIncrement(&device->base.presentInFlight);

    if (device->base.presentLockInit)
        EnterCriticalSection(&device->base.presentLock);

    if (pArgs->Flags.Resolve) {
        ID3D11DeviceContext1_ResolveSubresource(
            device->base.pCtx1,
            dst->base.pResource, pArgs->DstSubresource,
            src->base.pResource, pArgs->SrcSubresource,
            dst->base.Format);
    } else {
        UINT src_w = (pArgs->SrcRight  > pArgs->SrcLeft) ? (pArgs->SrcRight  - pArgs->SrcLeft) : 0u;
        UINT src_h = (pArgs->SrcBottom > pArgs->SrcTop)  ? (pArgs->SrcBottom - pArgs->SrcTop)  : 0u;
        UINT dst_w = (pArgs->DstRight  > pArgs->DstLeft) ? (pArgs->DstRight  - pArgs->DstLeft) : 0u;
        UINT dst_h = (pArgs->DstBottom > pArgs->DstTop)  ? (pArgs->DstBottom - pArgs->DstTop)  : 0u;

        bool need_rotate = (pArgs->Rotate == DXGI_DDI_MODE_ROTATION_ROTATE90 ||
                            pArgs->Rotate == DXGI_DDI_MODE_ROTATION_ROTATE180 ||
                            pArgs->Rotate == DXGI_DDI_MODE_ROTATION_ROTATE270);
        /* Avoid a full-resolution 3K pixel-shader pass + state save/restore when DXGI
         * sets Flags.Stretch on an identical 1:1 same-format non-rotating single-sample copy. */
        bool need_shader = (pArgs->Flags.Convert || need_rotate ||
                            src_w != dst_w || src_h != dst_h ||
                            src->base.Format != dst->base.Format ||
                            src->base.SampleDesc.Count > 1u || dst->base.SampleDesc.Count > 1u ||
                            src->base.pResource == dst->base.pResource);

        bool done = false;
        HRESULT blt_hr = S_OK;
        if (need_shader && src_w > 0u && src_h > 0u && dst_w > 0u && dst_h > 0u) {
            blt_hr = a740_dxgi_blt_stretch(device, dst, pArgs->DstSubresource,
                                           src, pArgs->SrcSubresource, pArgs);
            if (SUCCEEDED(blt_hr)) {
                done = true;
            }
        }
        if (!done && src_w > 0u && src_h > 0u && dst_w > 0u && dst_h > 0u) {
            bool can_raw_copy = (!need_rotate && !pArgs->Flags.Convert &&
                                 src_w == dst_w && src_h == dst_h &&
                                 src->base.Format == dst->base.Format &&
                                 src->base.SampleDesc.Count <= 1u &&
                                 dst->base.SampleDesc.Count <= 1u &&
                                 src->base.pResource != dst->base.pResource);
            if (!need_shader || can_raw_copy) {
                UINT cw = src_w < dst_w ? src_w : dst_w;
                UINT ch = src_h < dst_h ? src_h : dst_h;
                D3D11_BOX src_box = {
                    .left   = pArgs->SrcLeft,
                    .top    = pArgs->SrcTop,
                    .front  = 0,
                    .right  = pArgs->SrcLeft + cw,
                    .bottom = pArgs->SrcTop  + ch,
                    .back   = 1,
                };
                ID3D11DeviceContext1_CopySubresourceRegion(
                    device->base.pCtx1,
                    dst->base.pResource, pArgs->DstSubresource,
                    pArgs->DstLeft, pArgs->DstTop, 0,
                    src->base.pResource, pArgs->SrcSubresource, &src_box);
                done = true;
            } else {
                A740_ERR("Blt1: shader path failed (rot=%u conv=%u %ux%u->%ux%u fmt %u->%u) hr=0x%08lx",
                         (unsigned)pArgs->Rotate, (unsigned)pArgs->Flags.Convert,
                         src_w, src_h, dst_w, dst_h,
                         (unsigned)src->base.Format, (unsigned)dst->base.Format,
                         (unsigned long)blt_hr);
                if (device->base.presentLockInit)
                    LeaveCriticalSection(&device->base.presentLock);
                InterlockedDecrement(&device->base.presentInFlight);
                return FAILED(blt_hr) ? blt_hr : E_FAIL;
            }
        }
    }

    if (device->base.presentLockInit)
        LeaveCriticalSection(&device->base.presentLock);

    HRESULT hr = S_OK;
    if (pArgs->Flags.Present) {
        /* Redirected/shared BitBlt present relies on KMD Bo->LastFence ordering (run_ahead=1);
         * direct primary Blt-Present drains before returning to GDI scanout. */
        hr = dst->base.IsPresentable ? a740_sync_gpu_done(device) : a740_sync_gpu_paced(device, 1u);
    } else if (dst->base.IsShared) {
        /* Non-Present shared Blt: submit into KMD RING[2] FIFO (stamps Bo->LastFence)
         * without stalling the producer CPU thread. */
        if (device->base.pDev1 &&
            FAILED(DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands(device->base.pDev1)) &&
            device->base.pCtx1) {
            ID3D11DeviceContext1_Flush(device->base.pCtx1);
        }
    }

    InterlockedDecrement(&device->base.presentInFlight);
    return hr;
}

HRESULT APIENTRY a740_dxgi_blt(DXGI_DDI_ARG_BLT *pArgs) {
    if (!pArgs || !pArgs->hSrcResource)
        return E_INVALIDARG;
    A740D11Resource *src = (A740D11Resource *)(uintptr_t)pArgs->hSrcResource;
    DXGI_DDI_ARG_BLT1 args1 = {
        .hDevice        = pArgs->hDevice,
        .hDstResource   = pArgs->hDstResource,
        .DstSubresource = pArgs->DstSubresource,
        .DstLeft        = pArgs->DstLeft,
        .DstTop         = pArgs->DstTop,
        .DstRight       = pArgs->DstRight,
        .DstBottom      = pArgs->DstBottom,
        .hSrcResource   = pArgs->hSrcResource,
        .SrcSubresource = pArgs->SrcSubresource,
        .SrcLeft        = 0,
        .SrcTop         = 0,
        .SrcRight       = src->base.Width,
        .SrcBottom      = src->base.Height,
        .Flags          = pArgs->Flags,
        .Rotate         = pArgs->Rotate,
    };
    return a740_dxgi_blt1(&args1);
}

/* =========================================================================
 * Other DXGI DDI Callbacks
 * ========================================================================= */
HRESULT APIENTRY a740_dxgi_get_gamma_caps(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *pArgs) {
    if (!pArgs || !pArgs->pGammaCapabilities)
        return E_INVALIDARG;
    pArgs->pGammaCapabilities->ScaleAndOffsetSupported = FALSE;
    pArgs->pGammaCapabilities->MinConvertedValue       = 0.0f;
    pArgs->pGammaCapabilities->MaxConvertedValue       = 1.0f;
    pArgs->pGammaCapabilities->NumGammaControlPoints   = 17;
    for (UINT i = 0; i < 17; i++)
        pArgs->pGammaCapabilities->ControlPointPositions[i] = (float)i / 16.0f;
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_set_display_mode(DXGI_DDI_ARG_SETDISPLAYMODE *pArgs) {
    if (!pArgs || !pArgs->hDevice || !pArgs->hResource) {
        A740_ERR("SetDisplayMode: E_INVALIDARG");
        return E_INVALIDARG;
    }
    A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    A740D11Resource *res  = (A740D11Resource *)(uintptr_t)pArgs->hResource;
    A740_INFO("SetDisplayMode: res=%p alloc=0x%x %ux%u",
              (void *)res, (unsigned)res->base.hKMAllocation, res->base.Width, res->base.Height);
    if (!res->base.hKMAllocation || !device->base.KTCallbacks.pfnSetDisplayModeCb) {
        A740_ERR("SetDisplayMode: missing alloc=0x%x or SetDisplayModeCb=%p",
                 (unsigned)res->base.hKMAllocation,
                 (void *)(uintptr_t)device->base.KTCallbacks.pfnSetDisplayModeCb);
        return E_FAIL;
    }

    D3DDDICB_SETDISPLAYMODE dm = {0};
    dm.hPrimaryAllocation = res->base.hKMAllocation;
    HRESULT hr = device->base.KTCallbacks.pfnSetDisplayModeCb(device->base.hRTDevice.handle, &dm);
    if (FAILED(hr))
        A740_ERR("SetDisplayModeCb failed hr=0x%08lx alloc=0x%x", (unsigned long)hr, (unsigned)dm.hPrimaryAllocation);
    return hr;
}

HRESULT APIENTRY a740_dxgi_set_resource_priority(DXGI_DDI_ARG_SETRESOURCEPRIORITY *pArgs) {
    (void)pArgs;
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_query_resource_residency(DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *pArgs) {
    if (!pArgs || !pArgs->hDevice)
        return E_INVALIDARG;
    A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    HRESULT ret = S_OK;

    for (UINT i = 0; i < pArgs->Resources; i++) {
        A740D11Resource *res = (A740D11Resource *)(uintptr_t)pArgs->pResources[i];
        if (!res || res->base.hKMAllocation == 0 || !device->base.KTCallbacks.pfnQueryResidencyCb) {
            pArgs->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
            continue;
        }
        D3DDDI_RESIDENCYSTATUS st = D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY;
        D3DDDICB_QUERYRESIDENCY q = {
            .NumAllocations   = 1,
            .HandleList       = &res->base.hKMAllocation,
            .pResidencyStatus = &st,
        };
        HRESULT hr = device->base.KTCallbacks.pfnQueryResidencyCb(device->base.hRTDevice.handle, &q);
        if (FAILED(hr))
            return hr;
        switch (st) {
            case D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY:
                pArgs->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
                break;
            case D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY:
                pArgs->pStatus[i] = DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY;
                break;
            default:
                pArgs->pStatus[i] = DXGI_DDI_RESIDENCY_EVICTED_TO_DISK;
                break;
        }
    }
    return ret;
}

#ifndef TOPAZGPU_NR_WAIT_SCANOUT_IDLE
#define TOPAZGPU_NR_WAIT_SCANOUT_IDLE 0x1005u
#endif

/* 0x0557: The second argument is a WDDM allocation handle (res->base.hKMAllocation, a
 * D3DKMT_HANDLE), NOT the Turnip KMT global-share gem_bo.  The DBY KMD resolves it via
 * DxgkCbAcquireHandleData(DXGK_HANDLE_ALLOCATION) and waits until that allocation is no
 * longer scanned out / pending.  The parameter name and ABI are kept for compatibility. */
void a740_wait_scanout_idle(A740D11Device *device, uint32_t gem_bo, uint32_t timeout_ms) {
    if (!device || gem_bo == 0u || !device->base.pAdapter ||
        !device->base.pAdapter->hRTAdapter.handle ||
        !device->base.KTCallbacks.pfnEscapeCb) {
        return;
    }
    struct {
        uint32_t handle;
        uint32_t timeout_ms;
    } req = { gem_bo, timeout_ms };
    struct topazgpu_escape esc;
    memset(&esc, 0, sizeof(esc));
    esc.magic = TOPAZGPU_ESC_MAGIC;
    esc.nr    = TOPAZGPU_NR_WAIT_SCANOUT_IDLE;
    esc.size  = (uint32_t)sizeof(req);
    memcpy(esc.data, &req, sizeof(req));

    D3DDDICB_ESCAPE cb;
    memset(&cb, 0, sizeof(cb));
    cb.hDevice               = device->base.hRTDevice.handle;
    cb.pPrivateDriverData    = &esc;
    cb.PrivateDriverDataSize = sizeof(esc);
    (void)device->base.KTCallbacks.pfnEscapeCb(device->base.pAdapter->hRTAdapter.handle, &cb);
}

HRESULT APIENTRY a740_dxgi_rotate_resource_identities(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *pArgs) {
    if (!pArgs || !pArgs->hDevice || pArgs->Resources <= 1u)
        return S_OK;

    A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    device->base.lastFlipChainLength = pArgs->Resources;

    AcquireSRWLockExclusive(&device->base.viewListLock);
    A740D11Resource first = *(A740D11Resource *)(uintptr_t)pArgs->pResources[0];
    for (UINT i = 0; i + 1u < pArgs->Resources; i++) {
        A740D11Resource *curr = (A740D11Resource *)(uintptr_t)pArgs->pResources[i];
        A740D11Resource *next = (A740D11Resource *)(uintptr_t)pArgs->pResources[i + 1u];
        D3D10DDI_HRTRESOURCE rt = curr->base.hRTResource;
        TRITON_VIEWLINK *views  = curr->base.pViewList;
        *curr = *next;
        curr->base.hRTResource = rt;
        curr->base.pViewList   = views;
    }
    A740D11Resource *last = (A740D11Resource *)(uintptr_t)pArgs->pResources[pArgs->Resources - 1u];
    D3D10DDI_HRTRESOURCE rt = last->base.hRTResource;
    TRITON_VIEWLINK *views  = last->base.pViewList;
    *last = first;
    last->base.hRTResource = rt;
    last->base.pViewList   = views;
    A740D11Resource *new_back = (A740D11Resource *)(uintptr_t)pArgs->pResources[0];
    if (new_back) {
        new_back->needs_scanout_wait = (new_back->base.hKMAllocation != 0u) ? TRUE : FALSE;
        if (device->wsi_shell_mode && device->wsi_shell) {
            InterlockedExchange((volatile LONG *)&device->wsi_shell->current_slot, (LONG)new_back->wsi_slot);
        }
    }
    ReleaseSRWLockExclusive(&device->base.viewListLock);

    if (device->wsi_shell_mode)
        return S_OK;

    for (UINT i = 0; i < pArgs->Resources; i++) {
        A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pResources[i];
        tritonResourceRecreateViews(&device->base, &r->base);
    }

    if (device->base.pUMCallbacks) {
        device->base.pUMCallbacks->pfnStateVsSrvCb(device->base.hRTCoreLayer, 0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
        device->base.pUMCallbacks->pfnStateGsSrvCb(device->base.hRTCoreLayer, 0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
        device->base.pUMCallbacks->pfnStatePsSrvCb(device->base.hRTCoreLayer, 0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
        if (device->base.uIfVersion >= D3D11_0_DDI_INTERFACE_VERSION) {
            device->base.pUMCallbacks->pfnStateHsSrvCb(device->base.hRTCoreLayer, 0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
            device->base.pUMCallbacks->pfnStateDsSrvCb(device->base.hRTCoreLayer, 0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
            device->base.pUMCallbacks->pfnStateCsSrvCb(device->base.hRTCoreLayer, 0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
            device->base.pUMCallbacks->pfnStateCsUavCb(device->base.hRTCoreLayer, 0, D3D11_PS_CS_UAV_REGISTER_COUNT);
        }
        device->base.pUMCallbacks->pfnStateOmRenderTargetsCb(device->base.hRTCoreLayer);
    }

    /* Defer scanout-idle wait until the first Clear/SetRenderTargets/Copy into new_back
     * so SwapChain->Present1() returns immediately before VSync (keeps full 120 Hz pacing
     * in Chromium/Viz while still blocking mid-scanout GMEM overwrites on 2-buffer chains). */
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_resolve_shared_resource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *pArgs) {
    if (!pArgs || !pArgs->hDevice)
        return E_INVALIDARG;
    A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    if (device && device->base.pDev1) {
        if (FAILED(ID3D11Device1_GetDeviceRemovedReason(device->base.pDev1))) {
            device->base.presentFenceDisabled = TRUE;
            tritonSetError(&device->base, D3DDDIERR_DEVICEREMOVED);
            return D3DDDIERR_DEVICEREMOVED;
        }
        /* Non-blocking flush into KMD RING[2] FIFO stamps Bo->LastFence without
         * stalling the producer CPU thread on ResolveSharedResource! */
        if (FAILED(DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands(device->base.pDev1)) &&
            device->base.pCtx1) {
            ID3D11DeviceContext1_Flush(device->base.pCtx1);
        }
        return S_OK;
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_offer_resources(DXGI_DDI_ARG_OFFERRESOURCES *pArgs) {
    if (pArgs && pArgs->hDevice && pArgs->Resources > 0u) {
        A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
        a740_reap_retired_vk(device, FALSE);
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_offer_resources1(DXGI_DDI_ARG_OFFERRESOURCES1 *pArgs) {
    if (pArgs && pArgs->hDevice && pArgs->Resources > 0u) {
        A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
        a740_reap_retired_vk(device, FALSE);
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_reclaim_resources(DXGI_DDI_ARG_RECLAIMRESOURCES *pArgs) {
    if (!pArgs)
        return E_INVALIDARG;
    for (UINT i = 0; i < pArgs->Resources; i++) {
        if (pArgs->pDiscarded)
            pArgs->pDiscarded[i] = FALSE;
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_reclaim_resources1(DXGI_DDI_ARG_RECLAIMRESOURCES1 *pArgs) {
    if (!pArgs)
        return E_INVALIDARG;
    for (UINT i = 0; i < pArgs->Resources; i++) {
        if (pArgs->pResults)
            pArgs->pResults[i] = D3DDDI_RECLAIM_RESULT_OK;
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_check_present_duration_support(DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *pArgs) {
    if (!pArgs)
        return E_INVALIDARG;
    pArgs->ClosestSmallerDuration = 0u;
    pArgs->ClosestLargerDuration  = 0u;
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_trim_residency_set(DXGI_DDI_ARG_TRIMRESIDENCYSET *pArgs) {
    if (pArgs && pArgs->hDevice) {
        A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
        a740_reap_retired_vk(device, FALSE);
        /* Only hard-trim DXVK Vulkan chunks when dxgkrnl signals actual over-budget
         * pressure (TrimToBudget); routine PeriodicTrim on 12 GB UMA would wipe warm
         * DWM/StartMenu/ShellHost pools and cause 1-2s wake/drag allocation stalls. */
        if (pArgs->TrimFlags.TrimToBudget &&
            device->base.pDev1 &&
            SUCCEEDED(ID3D11Device1_GetDeviceRemovedReason(device->base.pDev1))) {
            DXVK_TrimMemory(device->base.pDev1);
        }
    }
    return S_OK;
}

static BOOL a740_dxgi_mpo_format_is_rgb(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return TRUE;
        default:
            return FALSE;
    }
}

HRESULT APIENTRY a740_dxgi_check_mpo_colorspace_support(DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT *pArgs) {
    if (!pArgs)
        return E_INVALIDARG;
    pArgs->Supported = FALSE;
    UINT cs = (UINT)pArgs->ColorSpace;
    if (a740_dxgi_mpo_format_is_rgb(pArgs->Format)) {
        /* 0=RGB_FULL_G22_NONE_P709, 1=RGB_STUDIO_G22_NONE_P709 */
        if (cs == 0u || cs == 1u) {
            pArgs->Supported = TRUE;
        }
    } else if (pArgs->Format == DXGI_FORMAT_NV12 && pArgs->VidPnSourceId == 0u) {
        /* 6/7=YCBCR_601, 8/9/14=YCBCR_709, 22=YCBCR_FULL_G22_NONE */
        if (cs == 6u || cs == 7u || cs == 8u || cs == 9u || cs == 14u || cs == 22u) {
            pArgs->Supported = TRUE;
        }
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_get_mpo_caps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *pArgs) {
    if (!pArgs)
        return E_INVALIDARG;
    memset(&pArgs->MultiplaneOverlayCaps, 0, sizeof(pArgs->MultiplaneOverlayCaps));
    if (pArgs->VidPnSourceId == 0u) {
        /* SM8250 DPU 6.0 Target 0: 3 SSPP pairs = Group 0 (VIG0+1: YUV/Scaled) + Group 1 (DMA0..3: 2x 1:1 RGB) */
        pArgs->MultiplaneOverlayCaps.MaxPlanes           = 3u;
        pArgs->MultiplaneOverlayCaps.NumCapabilityGroups = 2u;
    } else {
        pArgs->MultiplaneOverlayCaps.MaxPlanes           = 1u;
        pArgs->MultiplaneOverlayCaps.NumCapabilityGroups = 1u;
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_get_mpo_group_caps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS *pArgs) {
    if (!pArgs)
        return E_INVALIDARG;
    memset(&pArgs->MultiplaneOverlayGroupCaps, 0, sizeof(pArgs->MultiplaneOverlayGroupCaps));
    if (pArgs->VidPnSourceId == 0u && pArgs->GroupIndex == 0u) {
        /* Group 0: VIG0+VIG1 (RGB + YUV NV12 + QSEED3L bilinear scaling 0.25x..8.0x) */
        pArgs->MultiplaneOverlayGroupCaps.NumPlanes        = 1u;
        pArgs->MultiplaneOverlayGroupCaps.MaxStretchFactor = 8.0f;
        pArgs->MultiplaneOverlayGroupCaps.MaxShrinkFactor  = 0.25f;
        pArgs->MultiplaneOverlayGroupCaps.OverlayCaps      =
            DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_RGB |
            DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_YUV |
            DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_BILINEAR_FILTER;
    } else if (pArgs->VidPnSourceId == 0u && pArgs->GroupIndex == 1u) {
        /* Group 1: DMA0+1, DMA2+3 (2x 1:1 RGB/BGRA/RGBA + Premultiplied Alpha) */
        pArgs->MultiplaneOverlayGroupCaps.NumPlanes        = 2u;
        pArgs->MultiplaneOverlayGroupCaps.MaxStretchFactor = 1.0f;
        pArgs->MultiplaneOverlayGroupCaps.MaxShrinkFactor  = 1.0f;
        pArgs->MultiplaneOverlayGroupCaps.OverlayCaps      =
            DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_RGB;
    } else {
        pArgs->MultiplaneOverlayGroupCaps.NumPlanes        = 1u;
        pArgs->MultiplaneOverlayGroupCaps.MaxStretchFactor = 1.0f;
        pArgs->MultiplaneOverlayGroupCaps.MaxShrinkFactor  = 1.0f;
        pArgs->MultiplaneOverlayGroupCaps.OverlayCaps      =
            DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS_RGB;
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_get_mpo_filter_range(void *pArgs) {
    (void)pArgs;
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_check_mpo_support(DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT *pArgs) {
    if (!pArgs)
        return E_INVALIDARG;
    pArgs->Supported = FALSE;
    if (pArgs->NumPlaneInfo == 0u || pArgs->NumPlaneInfo > 3u || !pArgs->pPlaneInfo)
        return S_OK;
    if (pArgs->VidPnSourceId != 0u && pArgs->NumPlaneInfo > 1u)
        return S_OK;

    UINT vig_used = 0u;
    for (UINT i = 0u; i < pArgs->NumPlaneInfo; i++) {
        const struct DXGI_DDI_CHECK_MULTIPLANEOVERLAYSUPPORT_PLANE_INFO *pl = &pArgs->pPlaneInfo[i];
        A740D11Resource *res = (A740D11Resource *)(uintptr_t)pl->hResource;
        if (!res || res->is_optimal_shared)
            return S_OK;
        BOOL is_yuv = (res->base.Format == DXGI_FORMAT_NV12);
        if (!is_yuv && !a740_dxgi_mpo_format_is_rgb(res->base.Format))
            return S_OK;
        if (pl->PlaneAttributes.Rotation != DXGI_DDI_MODE_ROTATION_IDENTITY)
            return S_OK;
        if ((pl->PlaneAttributes.Flags & 3u) != 0u)
            return S_OK;
        LONG sw = pl->PlaneAttributes.SrcRect.right  - pl->PlaneAttributes.SrcRect.left;
        LONG sh = pl->PlaneAttributes.SrcRect.bottom - pl->PlaneAttributes.SrcRect.top;
        LONG dw = pl->PlaneAttributes.DstRect.right  - pl->PlaneAttributes.DstRect.left;
        LONG dh = pl->PlaneAttributes.DstRect.bottom - pl->PlaneAttributes.DstRect.top;
        if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
            return S_OK;
        BOOL scaled = (sw != dw || sh != dh);
        if (is_yuv || scaled) {
            if (pArgs->VidPnSourceId != 0u || vig_used >= 1u)
                return S_OK;
            if (dw > sw * 8 || sw > dw * 4 || dh > sh * 8 || sh > dh * 4)
                return S_OK;
            vig_used++;
        }
    }
    pArgs->Supported = TRUE;
    return S_OK;
}

#define DBY_ELISH_ESCAPE_MPO3_MAGIC 0x334F504Du
#define DBY_ELISH_MPO3_MAX_PLANES   3u
struct dby_elish_escape_mpo3_plane {
    UINT64 cpu_va;
    UINT64 size;
    UINT   pitch;
    UINT   format;
    UINT   layer_index;
    UINT   alpha_blend;
    INT    src_l, src_t, src_r, src_b;
    INT    dst_l, dst_t, dst_r, dst_b;
};
struct dby_elish_escape_mpo3 {
    UINT magic;
    UINT plane_count;
    UINT flags;
    UINT status;
    struct dby_elish_escape_mpo3_plane planes[DBY_ELISH_MPO3_MAX_PLANES];
};

static UINT dby_dxgi_to_d3d_fmt(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return 21u;  /* A8R8G8B8 */
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return 22u;  /* X8R8G8B8 */
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return 32u;  /* A8B8G8R8 */
    case DXGI_FORMAT_R10G10B10A2_UNORM:   return 31u;  /* A2B10G10R10 (0x054A U-H1: HDR10/10-bit) */
    case DXGI_FORMAT_R16G16B16A16_FLOAT:  return 113u; /* A16B16G16R16F (0x054A U-H1: FP16 scRGB) */
    default:                              return 0u;   /* unsupported: fall back safely */
    }
}

static BOOL dby_ensure_plane_mapped(A740D11Device *device, A740D11Resource *r) {
    if (!device || !r || r->vk_memory == VK_NULL_HANDLE || r->vk_image == VK_NULL_HANDLE ||
        !device->vk_dev || !device->vk_MapMemory || !device->vk_GetImageSubresourceLayout)
        return FALSE;
    if (!r->gop_mapped) {
        VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u };
        VkSubresourceLayout lay;
        memset(&lay, 0, sizeof(lay));
        device->vk_GetImageSubresourceLayout(device->vk_dev, r->vk_image, &sub, &lay);
        if (lay.offset == 0 && lay.rowPitch >= (VkDeviceSize)r->base.Width * 4u) {
            void *mapped = NULL;
            if (device->vk_MapMemory(device->vk_dev, r->vk_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS && mapped) {
                r->gop_mapped = mapped;
                r->gop_pitch  = (UINT)lay.rowPitch;
                r->gop_offset = lay.offset;
            }
        }
    }
    return (r->gop_mapped && r->gop_offset == 0 && (((uintptr_t)r->gop_mapped) & 0xFFFull) == 0u) ? TRUE : FALSE;
}

#if 0 /* 0x0555: Retired legacy UMD MPO3 escape commit; KMD EgSetVidPnSourceAddressWithMultiPlaneOverlay3 is now sole HW writer. */
static BOOL dby_mpo3_commit_planes_mpo(A740D11Device *device, const DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *pArgs) {
    if (!device || device->dby_fb_rot != 1u)
        return FALSE;
    struct dby_elish_escape_mpo3 esc;
    memset(&esc, 0, sizeof(esc));
    esc.magic = DBY_ELISH_ESCAPE_MPO3_MAGIC;
    UINT out_cnt = 0u;
    for (UINT i = 0u; i < pArgs->PresentPlaneCount && out_cnt < DBY_ELISH_MPO3_MAX_PLANES; i++) {
        if (!pArgs->pPresentPlanes[i].Enabled || !pArgs->pPresentPlanes[i].hResource)
            continue;
        if (pArgs->pPresentPlanes[i].PlaneAttributes.Rotation != DXGI_DDI_MODE_ROTATION_IDENTITY)
            return FALSE;
        A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pPresentPlanes[i].hResource;
        UINT d3d_fmt = dby_dxgi_to_d3d_fmt(r->base.Format);
        if (d3d_fmt == 0u || !dby_ensure_plane_mapped(device, r))
            return FALSE;
        struct dby_elish_escape_mpo3_plane *dp = &esc.planes[out_cnt++];
        dp->cpu_va      = (UINT64)(uintptr_t)r->gop_mapped;
        dp->size        = (UINT64)r->gop_pitch * (UINT64)r->base.Height;
        dp->pitch       = r->gop_pitch;
        dp->format      = d3d_fmt;
        dp->layer_index = i;
        dp->alpha_blend = (pArgs->pPresentPlanes[i].PlaneAttributes.Blend & 1u) ? 1u : 0u;
        dp->src_l       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.left;
        dp->src_t       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.top;
        dp->src_r       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.right;
        dp->src_b       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.bottom;
        dp->dst_l       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.left;
        dp->dst_t       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.top;
        dp->dst_r       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.right;
        dp->dst_b       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.bottom;
    }
    if (out_cnt < 2u)
        return FALSE;
    esc.plane_count = out_cnt;
    return (dby_fb_escape(device, &esc, (UINT)sizeof(esc)) && esc.status != 0u) ? TRUE : FALSE;
}

static BOOL dby_mpo3_commit_planes_mpo1(A740D11Device *device, const DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *pArgs) {
    if (!device || device->dby_fb_rot != 1u)
        return FALSE;
    struct dby_elish_escape_mpo3 esc;
    memset(&esc, 0, sizeof(esc));
    esc.magic = DBY_ELISH_ESCAPE_MPO3_MAGIC;
    UINT out_cnt = 0u;
    for (UINT i = 0u; i < pArgs->PresentPlaneCount && out_cnt < DBY_ELISH_MPO3_MAX_PLANES; i++) {
        if (!pArgs->pPresentPlanes[i].Enabled || !pArgs->pPresentPlanes[i].hResource)
            continue;
        if (pArgs->pPresentPlanes[i].PlaneAttributes.Rotation != DXGI_DDI_MODE_ROTATION_IDENTITY)
            return FALSE;
        A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pPresentPlanes[i].hResource;
        UINT d3d_fmt = dby_dxgi_to_d3d_fmt(r->base.Format);
        if (d3d_fmt == 0u || !dby_ensure_plane_mapped(device, r))
            return FALSE;
        struct dby_elish_escape_mpo3_plane *dp = &esc.planes[out_cnt++];
        dp->cpu_va      = (UINT64)(uintptr_t)r->gop_mapped;
        dp->size        = (UINT64)r->gop_pitch * (UINT64)r->base.Height;
        dp->pitch       = r->gop_pitch;
        dp->format      = d3d_fmt;
        dp->layer_index = i;
        dp->alpha_blend = (pArgs->pPresentPlanes[i].PlaneAttributes.Blend & 1u) ? 1u : 0u;
        dp->src_l       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.left;
        dp->src_t       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.top;
        dp->src_r       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.right;
        dp->src_b       = pArgs->pPresentPlanes[i].PlaneAttributes.SrcRect.bottom;
        dp->dst_l       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.left;
        dp->dst_t       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.top;
        dp->dst_r       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.right;
        dp->dst_b       = pArgs->pPresentPlanes[i].PlaneAttributes.DstRect.bottom;
    }
    if (out_cnt < 2u)
        return FALSE;
    esc.plane_count = out_cnt;
    return (dby_fb_escape(device, &esc, (UINT)sizeof(esc)) && esc.status != 0u) ? TRUE : FALSE;
}
#endif

/* 0x055G: Restore async run_ahead=1 for DWM MPO present now that 0x055E (node split) +
 * 0x055F (deferred paging / Segment 0 PT) + submission-queue barrier before DPIN are active.
 * DBY_DWM_FORCE_FULLSYNC=1 is a zero-reboot escape hatch back to 0x055D2b full sync. */
static UINT a740_dwm_fullsync_override(UINT run_ahead) {
    const char *e;
    if (run_ahead == 0u)
        return run_ahead;
    e = getenv("DBY_DWM_FORCE_FULLSYNC");
    if (e != NULL && e[0] == '1')
        return 0u;
    return run_ahead;
}

static UINT a740_dxgi_mpo_compute_run_ahead(A740D11Device *device, A740D11Resource *first_res) {
    /* 0x0541: Hard-cap run_ahead to 1 on 3+ buffer swapchains (0 on 2-buffer chains) to prevent
     * flooding the single GPU ring and doubling batch duration (b8Avg). */
    return (dby_mpo_chain_len(device, first_res) >= 3u) ? 1u : 0u;
}

HRESULT APIENTRY a740_dxgi_present_mpo(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *pArgs) {
    if (!pArgs || !pArgs->hDevice)
        return E_INVALIDARG;
    A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    A740_INFO("PresentMPO: planes=%u fl=0x%x int=%u",
              pArgs->PresentPlaneCount, (unsigned)pArgs->Flags.Value, (unsigned)pArgs->FlipInterval);
    if (!pArgs->pPresentPlanes || pArgs->PresentPlaneCount == 0u)
        return S_OK;

    A740D11Resource *first_res = NULL;
    UINT enabled_cnt = 0u;
    for (UINT i = 0u; i < pArgs->PresentPlaneCount; i++) {
        if (pArgs->pPresentPlanes[i].Enabled && pArgs->pPresentPlanes[i].hResource) {
            A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pPresentPlanes[i].hResource;
            if (r && r->base.hKMAllocation != 0u) {
                if (!first_res) first_res = r;
                enabled_cnt++;
            }
        }
    }
    if (enabled_cnt == 0u)
        return S_OK;

    if (device->dxgi_callbacks && device->dxgi_callbacks->pfnPresentMultiplaneOverlayCb) {
        InterlockedIncrement(&device->base.presentInFlight);
        BOOL async_dflp = (enabled_cnt == 1u && dby_can_direct_flip_async(device, first_res));
        UINT run_ahead = (async_dflp || enabled_cnt >= 2u) ? a740_dxgi_mpo_compute_run_ahead(device, first_res) : 0u;
        run_ahead = a740_dwm_fullsync_override(run_ahead);   /* 0x055G: async default, env=1 fullsync */
        HRESULT hr = a740_sync_gpu_paced(device, run_ahead);
        if (SUCCEEDED(hr) && enabled_cnt == 1u && first_res) {
            if (run_ahead != 0u && device->base.pDev1)
                (void)DXVK_IDXGIVkInteropDevice1_SyncSubmissionQueue(device->base.pDev1);
            (void)dby_gpu_present_primary(device, first_res, TRUE, async_dflp);
        }
        if (SUCCEEDED(hr)) {
            if (device->base.presentLockInit)
                EnterCriticalSection(&device->base.kmCtxLock);
            hr = a740_ensure_km_context_locked(device);
            if (SUCCEEDED(hr)) {
                DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY cb;
                memset(&cb, 0, sizeof(cb));
                cb.pDXGIContext = pArgs->pDXGIContext;
                cb.hContext     = device->base.hKMContext;
                DWORD out_cnt = 0u;
                for (UINT i = 0u; i < pArgs->PresentPlaneCount &&
                                  out_cnt < DXGI_DDI_MAX_MULTIPLANE_OVERLAY_ALLOCATIONS; i++) {
                    if (pArgs->pPresentPlanes[i].Enabled && pArgs->pPresentPlanes[i].hResource) {
                        A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pPresentPlanes[i].hResource;
                        if (r && r->base.hKMAllocation != 0u) {
                            cb.AllocationInfo[out_cnt].PresentAllocation = r->base.hKMAllocation;
                            cb.AllocationInfo[out_cnt].SubResourceIndex  = pArgs->pPresentPlanes[i].SubResourceIndex;
                            out_cnt++;
                        }
                    }
                }
                cb.AllocationInfoCount = out_cnt;
                hr = device->dxgi_callbacks->pfnPresentMultiplaneOverlayCb(device->base.hRTDevice.handle, &cb);
            }
            if (device->base.presentLockInit)
                LeaveCriticalSection(&device->base.kmCtxLock);
        }
        InterlockedDecrement(&device->base.presentInFlight);
        if (SUCCEEDED(hr)) {
            /* 0x0547 (U-C3): Advance estd_present_seq in MPO mode so CPU-fallback ESTD GDI updates. */
            device->estd_present_seq++;
            if (device->retired_count > 0u)
                a740_reap_retired_vk(device, FALSE);
            tritonPerformAmortizedProcessing(&device->base);
        }
        return hr;
    }

    for (UINT i = 0u; i < pArgs->PresentPlaneCount; i++) {
        if (pArgs->pPresentPlanes[i].Enabled && pArgs->pPresentPlanes[i].hResource) {
            DXGI_DDI_ARG_PRESENT p0 = {0};
            p0.hDevice             = pArgs->hDevice;
            p0.hSurfaceToPresent   = pArgs->pPresentPlanes[i].hResource;
            p0.SrcSubResourceIndex = pArgs->pPresentPlanes[i].SubResourceIndex;
            p0.pDXGIContext        = pArgs->pDXGIContext;
            p0.Flags               = pArgs->Flags;
            p0.FlipInterval        = pArgs->FlipInterval;
            return a740_dxgi_present(&p0);
        }
    }
    return S_OK;
}

HRESULT APIENTRY a740_dxgi_present_mpo1(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *pArgs) {
    if (!pArgs || !pArgs->hDevice)
        return E_INVALIDARG;
    A740D11Device *device = (A740D11Device *)(uintptr_t)pArgs->hDevice;
    A740_INFO("PresentMPO1: planes=%u fl=0x%x int=%u",
              pArgs->PresentPlaneCount, (unsigned)pArgs->Flags.Value, (unsigned)pArgs->FlipInterval);
    if (!pArgs->pPresentPlanes || pArgs->PresentPlaneCount == 0u)
        return S_OK;

    A740D11Resource *first_res = NULL;
    UINT enabled_cnt = 0u;
    for (UINT i = 0u; i < pArgs->PresentPlaneCount; i++) {
        if (pArgs->pPresentPlanes[i].Enabled && pArgs->pPresentPlanes[i].hResource) {
            A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pPresentPlanes[i].hResource;
            if (r && r->base.hKMAllocation != 0u) {
                if (!first_res) first_res = r;
                enabled_cnt++;
            }
        }
    }
    if (device->dxgi_callbacks && device->dxgi_callbacks->pfnPresentMultiplaneOverlay1Cb) {
        InterlockedIncrement(&device->base.presentInFlight);
        HRESULT hr = S_OK;
        if (enabled_cnt > 0u) {
            BOOL async_dflp = (enabled_cnt == 1u && dby_can_direct_flip_async(device, first_res));
            UINT run_ahead = (async_dflp || enabled_cnt >= 2u) ? a740_dxgi_mpo_compute_run_ahead(device, first_res) : 0u;
            run_ahead = a740_dwm_fullsync_override(run_ahead);   /* 0x055G: async default, env=1 fullsync */
            hr = a740_sync_gpu_paced(device, run_ahead);
            if (SUCCEEDED(hr) && enabled_cnt == 1u && first_res) {
                if (run_ahead != 0u && device->base.pDev1)
                    (void)DXVK_IDXGIVkInteropDevice1_SyncSubmissionQueue(device->base.pDev1);
                (void)dby_gpu_present_primary(device, first_res, TRUE, async_dflp);
            }
        }
        if (SUCCEEDED(hr)) {
            if (device->base.presentLockInit)
                EnterCriticalSection(&device->base.kmCtxLock);
            hr = a740_ensure_km_context_locked(device);
            if (SUCCEEDED(hr)) {
                UINT count = pArgs->PresentPlaneCount;
                if (count > 8u) count = 8u;
                DXGIDDI_MULTIPLANE_OVERLAY_PLANE_INFO  plane_infos[8];
                DXGIDDI_MULTIPLANE_OVERLAY_PLANE_INFO *plane_ptrs[8];
                HANDLE        ctx_list[8];
                D3DKMT_HANDLE alloc_list[8];
                memset(plane_infos, 0, sizeof(plane_infos));
                for (UINT i = 0u; i < count; i++) {
                    plane_ptrs[i] = &plane_infos[i];
                    /* Windows 11 d3d11.dll (pfnPresentMultiplaneOverlay1Cb) unconditionally
                     * dereferences ppPresentPlanes[0]->pContextList[0] when ALL planes are
                     * disabled (ContextCount==0, e.g. ESC exiting fullscreen MPO), crashing
                     * dwm.exe with 0xc0000005 if pContextList is NULL! Always provide a valid
                     * context handle on every plane entry while leaving pAllocationList NULL
                     * for disabled planes. */
                    ctx_list[i]                 = device->base.hKMContext;
                    plane_infos[i].ContextCount = 1u;
                    plane_infos[i].pContextList = &ctx_list[i];
                    if (pArgs->pPresentPlanes[i].Enabled && pArgs->pPresentPlanes[i].hResource) {
                        A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pPresentPlanes[i].hResource;
                        if (r && r->base.hKMAllocation != 0u) {
                            alloc_list[i] = r->base.hKMAllocation;
                            plane_infos[i].pAllocationList = &alloc_list[i];
                        }
                    }
                }
                DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY1 cb;
                memset(&cb, 0, sizeof(cb));
                cb.pDXGIContext      = pArgs->pDXGIContext;
                cb.PresentPlaneCount = (DWORD)count;
                cb.ppPresentPlanes   = plane_ptrs;
                hr = device->dxgi_callbacks->pfnPresentMultiplaneOverlay1Cb(device->base.hRTDevice.handle, &cb);
            }
            if (device->base.presentLockInit)
                LeaveCriticalSection(&device->base.kmCtxLock);
        }
        InterlockedDecrement(&device->base.presentInFlight);
        if (SUCCEEDED(hr)) {
            /* 0x0547 (U-C3): Advance estd_present_seq in MPO mode so CPU-fallback ESTD GDI updates. */
            device->estd_present_seq++;
            if (device->retired_count > 0u)
                a740_reap_retired_vk(device, FALSE);
            tritonPerformAmortizedProcessing(&device->base);
        }
        return hr;
    }

    if (device->dxgi_callbacks && device->dxgi_callbacks->pfnPresentMultiplaneOverlayCb) {
        InterlockedIncrement(&device->base.presentInFlight);
        BOOL async_dflp = (enabled_cnt == 1u && dby_can_direct_flip_async(device, first_res));
        UINT run_ahead = (async_dflp || enabled_cnt >= 2u) ? a740_dxgi_mpo_compute_run_ahead(device, first_res) : 0u;
        run_ahead = a740_dwm_fullsync_override(run_ahead);   /* 0x055G: async default, env=1 fullsync */
        HRESULT hr = a740_sync_gpu_paced(device, run_ahead);
        if (SUCCEEDED(hr) && enabled_cnt == 1u && first_res) {
            if (run_ahead != 0u && device->base.pDev1)
                (void)DXVK_IDXGIVkInteropDevice1_SyncSubmissionQueue(device->base.pDev1);
            (void)dby_gpu_present_primary(device, first_res, TRUE, async_dflp);
        }
        if (SUCCEEDED(hr)) {
            if (device->base.presentLockInit)
                EnterCriticalSection(&device->base.kmCtxLock);
            hr = a740_ensure_km_context_locked(device);
            if (SUCCEEDED(hr)) {
                DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY cb;
                memset(&cb, 0, sizeof(cb));
                cb.pDXGIContext = pArgs->pDXGIContext;
                cb.hContext     = device->base.hKMContext;
                DWORD out_cnt = 0u;
                for (UINT i = 0u; i < pArgs->PresentPlaneCount &&
                                  out_cnt < DXGI_DDI_MAX_MULTIPLANE_OVERLAY_ALLOCATIONS; i++) {
                    if (pArgs->pPresentPlanes[i].Enabled && pArgs->pPresentPlanes[i].hResource) {
                        A740D11Resource *r = (A740D11Resource *)(uintptr_t)pArgs->pPresentPlanes[i].hResource;
                        if (r && r->base.hKMAllocation != 0u) {
                            cb.AllocationInfo[out_cnt].PresentAllocation = r->base.hKMAllocation;
                            cb.AllocationInfo[out_cnt].SubResourceIndex  = pArgs->pPresentPlanes[i].SubResourceIndex;
                            out_cnt++;
                        }
                    }
                }
                cb.AllocationInfoCount = out_cnt;
                hr = device->dxgi_callbacks->pfnPresentMultiplaneOverlayCb(device->base.hRTDevice.handle, &cb);
            }
            if (device->base.presentLockInit)
                LeaveCriticalSection(&device->base.kmCtxLock);
        }
        InterlockedDecrement(&device->base.presentInFlight);
        if (SUCCEEDED(hr)) {
            /* 0x0547 (U-C3): Advance estd_present_seq in MPO mode so CPU-fallback ESTD GDI updates. */
            device->estd_present_seq++;
            if (device->retired_count > 0u)
                a740_reap_retired_vk(device, FALSE);
            tritonPerformAmortizedProcessing(&device->base);
        }
        return hr;
    }

    for (UINT i = 0u; i < pArgs->PresentPlaneCount; i++) {
        if (pArgs->pPresentPlanes[i].Enabled && pArgs->pPresentPlanes[i].hResource) {
            DXGI_DDI_ARG_PRESENT p0 = {0};
            p0.hDevice             = pArgs->hDevice;
            p0.hSurfaceToPresent   = pArgs->pPresentPlanes[i].hResource;
            p0.SrcSubResourceIndex = pArgs->pPresentPlanes[i].SubResourceIndex;
            p0.pDXGIContext        = pArgs->pDXGIContext;
            p0.Flags               = pArgs->Flags;
            p0.FlipInterval        = pArgs->FlipInterval;
            return a740_dxgi_present(&p0);
        }
    }
    return S_OK;
}
