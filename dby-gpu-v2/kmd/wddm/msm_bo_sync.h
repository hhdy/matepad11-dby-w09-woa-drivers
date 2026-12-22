/* msm_bo_sync.h - DBY-W09 GPU v2 Phase 1 WDDM 2.7 MSM Escape / BO / Syncobj Engine */
#ifndef DBY_MSM_BO_SYNC_H
#define DBY_MSM_BO_SYNC_H

#include "dby_escape.h"
#include "msm_drm_k.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DBY_MAX_BOS      1024u
#define DBY_MAX_SYNCOBJS 512u
#define DBY_MAX_QUEUES   64u

typedef struct _DBY_BO_ENTRY {
    __u32 in_use, handle, flink_name, refcount, flags, madv;
    __u32 last_write_fence, last_consumer_fence, submit_pins, untracked_access;
    __u64 size, iova, cpu_va, mmap_offset, owner_tag, presented_dwm_seq;
    char  name[32];
} DBY_BO_ENTRY;

typedef struct _DBY_SYNCOBJ_ENTRY {
    __u32 in_use, handle, signaled;
    __s32 shared_fd;
    __u64 timeline_point, submitted_point, owner_tag;
} DBY_SYNCOBJ_ENTRY;

typedef struct _DBY_QUEUE_ENTRY {
    __u32 in_use, id, prio, flags, faults;
    __u64 owner_tag;
} DBY_QUEUE_ENTRY;

typedef struct _DBY_MSM_STATE {
    __u32 initialized, next_bo_handle, next_flink_name;
    __u32 next_syncobj_handle, next_syncobj_fd, next_queue_id;
    __u64 next_va_cursor, total_bo_bytes, dontneed_bytes, max_bo_bytes, bo_cap_bytes;
    __u32 active_bo_count, stretch_fill;
    __u64 present_serial;
    DBY_BO_ENTRY      bos[DBY_MAX_BOS];
    DBY_SYNCOBJ_ENTRY syncobjs[DBY_MAX_SYNCOBJS];
    DBY_QUEUE_ENTRY   queues[DBY_MAX_QUEUES];
} DBY_MSM_STATE;

typedef struct _DBY_TOPAZ_ALLOC_PARSED {
    __u64 size_aligned;
    __u32 std_type;
    __u32 width, height, pitch, format;
    __u32 bo, bo_offset, kind, flags;
    __u32 rotation;
    __u32 no_copy;
    __u32 is_primary;
    __u32 is_sysmem;
    __u32 is_vidmm_bo;
    __u32 compact_vidmm;
} DBY_TOPAZ_ALLOC_PARSED;

#define DBY_BO_RESERVE_BYTES       (128ULL * 1024ULL * 1024ULL)
#define DBY_BO_CRIT_RESERVE_BYTES  (96ULL * 1024ULL * 1024ULL)
#define DBY_BO_SMALL_LIMIT_BYTES   (4ULL * 1024ULL * 1024ULL)
#define DBY_BO_TINY_LIMIT_BYTES    (256ULL * 1024ULL)

__u64 DbyMsmEffectiveBoCap(__u64 max_bytes, __u64 req_bytes, int is_critical, __u64 proc_live_bytes);
int   DbyMsmHandleEscapeEx2(DBY_MSM_STATE *st, struct topazgpu_escape *esc, __u64 now_ns,
                            __u64 owner_tag, int is_critical);
int   DbyMsmSyncobjCheckReady(const DBY_MSM_STATE *st, const __u32 *handles, __u32 count,
                              __u32 flags, __u32 *out_first);
int   DbyMsmSyncobjResetArray(DBY_MSM_STATE *st, const __u32 *handles, __u32 count);
int   DbyMsmSyncobjSignalArray(DBY_MSM_STATE *st, const __u32 *handles, __u32 count);
int   DbyMsmSyncobjTimelineSignalArray(DBY_MSM_STATE *st, const __u32 *handles,
                                       const __u64 *points, __u32 count);
int   DbyMsmSyncobjTimelineQueryArray(const DBY_MSM_STATE *st, const __u32 *handles,
                                      __u64 *points, __u32 count, __u32 flags);
int   DbyMsmSyncobjTimelineCheckReady(const DBY_MSM_STATE *st, const __u32 *handles,
                                      const __u64 *points, __u32 count, __u32 flags,
                                      __u32 *out_first);
__u64 DbyMsmBoGetIova(const DBY_MSM_STATE *st, __u32 handle);

void  DbyMsmStateInit(DBY_MSM_STATE *st);
void  DbyMsmReleaseOwner(DBY_MSM_STATE *st, __u64 owner_tag);
int   DbyMsmBoPin(DBY_MSM_STATE *st, __u32 handle);
int   DbyMsmBoUnpin(DBY_MSM_STATE *st, __u32 handle);
int   DbyMsmBoSetWriteFence(DBY_MSM_STATE *st, __u32 handle, __u32 fence);
__u32 DbyMsmBoReadPresentFence(DBY_MSM_STATE *st, __u32 handle, __u32 *out_pinned, __u32 *out_untracked);
void  DbyMsmResetFences(DBY_MSM_STATE *st);
int   DbyMsmHandleEscape(DBY_MSM_STATE *st, struct topazgpu_escape *esc, __u64 now_ns);
int   DbyMsmHandleEscapeEx(DBY_MSM_STATE *st, struct topazgpu_escape *esc, __u64 now_ns, __u64 owner_tag);
int   DbyPresentShouldAccept(__u32 is_redirected_flip, __u32 is_flip, __u32 is_blt,
                             __u32 num_src, __u32 num_dst, __u32 display_ready);
int   DbyParseTopazAlloc(const void *priv, __u32 priv_size, __u64 max_bytes,
                         DBY_TOPAZ_ALLOC_PARSED *out);
__u32 DbyDcvsSelectPerfIndex(__u32 busy_permille, __u32 in_flight, __u32 idle_ms);

#ifdef _KERNEL_MODE
#include <ntddk.h>
BOOLEAN DbyCheckCrashGuardDisabled(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
