$ErrorActionPreference = 'Stop'
$Root = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2'

Write-Output "=== 1. UMD FILE-BY-FILE CHECK ==="
$umdA = "$Root\umd-dxvk"
$umdB = "$Root\ref\Adreno740-D3D11-DXVK"
$exts = @('.c','.h','.cpp','.py','.def')
$mapA = @{}
Get-ChildItem $umdA -Recurse -File | Where-Object {
    ($exts -contains $_.Extension) -and ($_.FullName -notmatch '\\(out|build|\.git|dxvk|mesa)\\')
} | ForEach-Object { $mapA[$_.FullName.Substring($umdA.Length+1)] = $_.FullName }

$mapB = @{}
Get-ChildItem $umdB -Recurse -File | Where-Object {
    ($exts -contains $_.Extension) -and ($_.FullName -notmatch '\\(out|build|\.git|dxvk|mesa)\\')
} | ForEach-Object { $mapB[$_.FullName.Substring($umdB.Length+1)] = $_.FullName }

$same = 0; $diff = 0
foreach ($rel in (($mapA.Keys + $mapB.Keys) | Sort-Object -Unique)) {
    if (-not $mapB.ContainsKey($rel)) {
        Write-Output "  ONLY_OURS: $rel"
    } elseif (-not $mapA.ContainsKey($rel)) {
        Write-Output "  ONLY_6SPRO: $rel"
    } else {
        $ha = (Get-FileHash $mapA[$rel] -Algorithm SHA256).Hash
        $hb = (Get-FileHash $mapB[$rel] -Algorithm SHA256).Hash
        if ($ha -eq $hb) {
            $same++
        } else {
            $diff++
            $la = (Get-Content $mapA[$rel]).Count
            $lb = (Get-Content $mapB[$rel]).Count
            Write-Output "  DIFF: $rel (ours=${la}L, 6spro=${lb}L)"
        }
    }
}
Write-Output "UMD_SUMMARY: identical=$same differing=$diff"

Write-Output ""
Write-Output "=== 2. KMD & UMD GAP VERIFICATION (0x0549b LIVE CODE) ==="
$dby = Get-Content "$Root\kmd\wddm\dbygpu.c" -Raw
$mpo = Get-Content "$Root\kmd\wddm\dpu6_mpo.c" -Raw
$msm = Get-Content "$Root\kmd\wddm\msm_bo_sync.c" -Raw
$pre = Get-Content "$Root\kmd\wddm\a650_preempt.c" -Raw
$cp  = Get-Content "$Root\kmd\hw_a650\gpu_cp.c" -Raw
$hfi = Get-Content "$Root\kmd\hw_a650\gmu_hfi.c" -Raw
$boot= Get-Content "$Root\kmd\hw_a650\gpu_boot.c" -Raw
$smmu= Get-Content "$Root\kmd\hw_a650\gpu_smmu.c" -Raw
$irq = Get-Content "$Root\kmd\irq_bridge\dbygpu_irq.c" -Raw
$inf = Get-Content "$Root\kmd\wddm\dbygpu.inf" -Raw
$dxgi= Get-Content "$Root\umd-dxvk\a740_dxgi.c" -Raw
$res = Get-Content "$Root\umd-dxvk\a740_resource.c" -Raw

function Check([string]$id, [bool]$ok, [string]$note) {
    $st = if ($ok) { 'ALIGNED/FIXED' } else { 'REMAINING_GAP' }
    Write-Output ("  [{0,-13}] {1,-6} : {2}" -f $st, $id, $note)
}

# Display / MPO3 / CB7
Check "D-C1"  ($dby -match 'RenderSeq' -and $dby -match 'DirectFence') "Per-frame/RenderSeq fence wait before flip (note: still DPIN-based, not full per-BO SubmitPins)"
Check "D-C2"  ($dby -match '0x0547 \(D-C2\)') "MPO3 guarded by g_DfpBusy + !EgFlipPending (check if ping-pong L3 PTE exists)"
Check "D-C2b" ($dby -match 'g_MdssMpoL3Va\[1\]' -or $dby -match 'MpoPingPong') "MPO3 ping-pong L3 PTE table (avoid overwriting live scanout PTE)"
Check "D-C3"  ($dby -match '0x0547 \(D-C3') "StopDevice stops threads before FB0/MPO cleanup (check S2CR/MMIO/timer restore)"
Check "D-C4"  ($dby -match '0x0547 \(D-C4\)') "EgMdssDirectPinUser releases pinRelHandle on early exit"
Check "D-C5"  ($dby -match '0x0547 \(D-C5\)') "Zero L3 PTE + TLBI before unlocking MDL; no unlock on timeout"
Check "D-C6"  ($dby -match '0x0547 \(D-C6\)') "Keep exact flushMask returned by Dpu6MpoRestoreSinglePlane"
Check "D-C7"  ($dby -match '0x0547 \(D-C7\)') "EgMdssDirectScanout coordinated under g_MdssDirectLock + g_DfpBusy"
Check "D-C8"  ($dby -match '0x0547 \(D-C8\)') "EgVsyncLatchedAddress CAS on armSeq"
Check "D-H4"  ($mpo -match 'PE_EXT_EDGE' -or $mpo -match 'LM_OUT_SIZE') "dpu6_mpo.c clears PE/DECIMATION/MULTIRECT & writes LM_OUT_SIZE/prev_flush"
Check "D-H7"  ($dby -match '0x0547 \(D-H7\)' -and $dby -match 'INTF_1_LINE_COUNT|LINE_COUNT') "VSync pauses in D3 + real EgGetScanLine hardware read"
Check "D-H10" ($dby -match 'BORDER_OUT' -and $dby -match 'ACTLR') "SMMU Stage-1 quiesce with BORDER_OUT + ACTLR check"

# WDDM DDI / BO / Sync
Check "W-C1"  ($dby -match '0x0545/0x0547 \(C1/C2/C5/W-C1\)') "Serialized odd/even seqlock g_DfpGen + atomic JobId"
Check "W-C2"  ($dby -match '0x0547/0x0549: Advance all nodes') "LastCompletedFence updated strictly under DIRQL sync"
Check "W-C3"  ($msm -match 'SubmitPins' -and $msm -match 'Mdl') "Full MsmBo with real MDL/VA/multi-AS VMA/SubmitPins"
Check "W-C4"  ($msm -match 'TOPAZGPU_ESCAPE_VM_BIND' -and $msm -match 'TOPAZGPU_ESCAPE_SYNCOBJ') "Full 16 TOPAZGPU escape opcodes (SYNCOBJ, VM_BIND, GEM_SUBMIT, etc.)"
Check "W-H1"  ($dby -match '0x0548 \(W-H1\)') "EG_ALLOCATION refcount + CloseAllocation/DestroyAllocation"
Check "W-H9"  ($inf -match 'dby_d3d11umd\.dll' -and $inf -match 'vulkan_freedreno') "dbygpu.inf CopyFiles & registry for UMD/Vulkan/D3D12"

# Scheduler / Preempt / IRQ / TDR
Check "S-C1"  ($dby -match 'strictly FIFO within each node') "Strict per-node FIFO (no intra-node reordering)"
Check "S-C2"  ($dby -match 'EG_PREEMPT_QUEUE') "Per-node PreemptCommand FIFO queue (no scalar overwrite)"
Check "S-C3"  ($dby -match '#define EG_NODE_COUNT\s+3u') "3-Node WDDM topology (3D / Copy+Paging / 3D Async)"
Check "S-C4"  ($irq -match 'GirqDsbSy\(\)' -and $dby -match '0x0548 \(S-C4\)') "Hardware IRQ bridge online with one-shot mask-before-clear + DsbSy()"
Check "S-C5"  ($dby -match 'GpuCpHardReset' -and $dby -match 'a6xx_progress') "Real HW TDR reset (GpuCpHardReset) + a6xx_progress() check"
Check "S-H1"  ($pre -match '0x0549 \(S-H1\)' -and $dby -match 'g_HwPreemptEnable') "HW 4-ring CP_PREEMPT implemented (currently opt-in default 0)"
Check "S-H2"  ($cp -match 'RPTR_SHADOW|CP_RB_RPTR_ADDR' -and $dby -match '0x0F.*CP_RESET_CONTEXT_STATE|CP_RESET_CONTEXT_STATE') "RPTR shadow writeback + CP_RESET_CONTEXT_STATE + LRZ flush"

# GMU / DCVS / Thermal / SMMU / Power
Check "G-C1"  ($dby -match 'EG_PTE_NG') "User TTBR0 PTE sets nG bit (bit 11)"
Check "G-C2"  ($dby -match '0x0547 \(G-C2/G-C3\)') "Unconditional NextAsid wraparound check"
Check "G-C3"  ($dby -match 'TLBIASID|0x610u') "Per-ASID TLBIASID invalidation"
Check "G-C4"  ($hfi -match 'cmd-db|SH0.*MC0|bw_level_num\s*>\s*2' -or $hfi -match '0x0548:.*ACV off') "Multi-level DDR BW table + ACV off at mid/low (check cmd-db)"
Check "G-C5"  ($cp -match 'GpuSmmuClearStallOnFault') "Clear SMMU stall-on-fault (CFCFG=0) after bring-up"
Check "G-C6"  ($dby -match 'SupportRuntimePowerManagement\s*=\s*TRUE') "SupportRuntimePowerManagement=TRUE + full D3/D0 GMU sleep/wake"
Check "G-H1"  ($hfi -match 'r0\s*<\s*1024|HFI_QUEUE_WORDS' -and $hfi -match 'seqnum\s*==\s*0') "HFI ring bounds/align/seqnum=0 hardening"
Check "G-H2"  ($hfi -match 'simple_ondemand|upthreshold') "20ms simple_ondemand DCVS (vs burst/idle step-down)"
Check "G-H3"  ($hfi -match 'DbyTsensPoll') "SM8250 TSENS thermal monitoring & throttling"
Check "G-H4a" ($cp -match 'cp protect programmed' -and $cp -notmatch 'cp protect skipped') "SM8250 CP_PROTECT active (currently disabled in 0x0549b)"
Check "G-H4b" ($cp -match 'a650_hwcg') "SM8250 a650_hwcg[] hardware clock gating table"
Check "G-H5"  ($cp -match 'MmUnmapIoSpace.*zap|zap.*MmUnmapIoSpace') "Unmap ZAP_REGION_PA before PAS_AUTH_RESET"
Check "G-H6"  ($dby -match 'BoIsWc|EG_PTE_NC.*0x44') "Separate WC/scanout NC PTE (0x44) vs cached LLC PTE (0xF4)"

# UMD
Check "U-C1"  ($dxgi -match 'dby_pin_cache|pinned_iova|gop_pinned') "UMD-side pin cache (avoid per-frame DPIN escape)"
Check "U-C2"  ($dxgi -match 'run_ahead\s*=\s*2|0x0549 \(U-C2\)') "UMD run_ahead & frame-0 lazy gop_mapped sync reuse"
Check "U-C3"  ($dxgi -match '0x0547 \(U-C3\)') "estd_present_seq incremented in MPO3"
Check "U-H1"  ($dxgi -match 'DXGI_FORMAT_NV12.*dby_dxgi_to_d3d_fmt|dby_dxgi_to_d3d_fmt[\s\S]{0,600}NV12') "dby_dxgi_to_d3d_fmt handles NV12/R10G10B10A2/FP16"
Check "U-H2"  ($dxgi -notmatch 'dby_direct_flip_disabled\s*=\s*TRUE') "DFLP transient failure does not permanently disable DirectFlip"
Check "U-H3"  ($dxgi -match 'EnterCriticalSection\(&device->base\.presentLock\)[\s\S]{0,300}GetCompletedValue') "dby_flip_thread_proc holds presentLock around fence calls"
