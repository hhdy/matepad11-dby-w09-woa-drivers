$ErrorActionPreference = 'Stop'
$path = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\trial-055e-nodesplit\kmd\wddm\dbygpu.c'
$enc = New-Object System.Text.UTF8Encoding($false)
$text = [System.IO.File]::ReadAllText($path, $enc)
$nl = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }

function Replace-Once([string]$src, [string]$old, [string]$new, [string]$label) {
    $idx = $src.IndexOf($old)
    if ($idx -lt 0) { throw "Pattern not found for $label" }
    if ($src.IndexOf($old, $idx + 1) -ge 0) { throw "Pattern matched multiple times for $label" }
    return $src.Substring(0, $idx) + $new + $src.Substring($idx + $old.Length)
}

# 1. Add DwmBurst right after PagingBurst
$oldField = "    ULONG PagingBurst;                      // 0x0549: prevent Node 1 paging burst starvation"
$newField = $oldField + $nl + "    ULONG DwmBurst;                         // 0x055E: prioritize Node 0 (DWM) over Node 2 (App)"
$text = Replace-Once $text $oldField $newField 'DwmBurst field'

# 2. Replace 1:1 round-robin picker with 3-level priority picker in EgCompleteOnce
$oldPicker = (@(
'        /* 0x0549: Priority-fair 3-node picker (strictly FIFO within each node so per-node',
'         * SubmissionFenceId monotonicity is mathematically guaranteed):',
'         * - Give Node 1 (Copy/Paging) priority up to 4 consecutive ops so VidMm never stalls,',
'         * - Round-robin Node 0 (3D) and Node 2 (3D Async). */',
'        if (a->QueueHead[1] != a->QueueTail[1] &&',
'            (a->PagingBurst < 4u ||',
'             (a->QueueHead[0] == a->QueueTail[0] && a->QueueHead[2] == a->QueueTail[2]))) {',
'            s = a->Queue[1][a->QueueHead[1] % EG_QUEUE];',
'            a->QueueHead[1]++;',
'            a->PagingBurst++;',
'            have = TRUE;',
'        } else {',
'            static const UINT kRenderOrder[2] = { 0u, 2u };',
'            UINT pickIdx;',
'            a->PagingBurst = 0u;',
'            for (pickIdx = 0u; pickIdx < 2u; pickIdx++) {',
'                UINT cand = kRenderOrder[(a->NodePickCursor + pickIdx) & 1u];',
'                if (a->QueueHead[cand] != a->QueueTail[cand]) {',
'                    s = a->Queue[cand][a->QueueHead[cand] % EG_QUEUE];',
'                    a->QueueHead[cand]++;',
'                    a->NodePickCursor = (a->NodePickCursor + pickIdx + 1u) & 1u;',
'                    have = TRUE;',
'                    break;',
'                }',
'            }',
'            if (!have && a->QueueHead[1] != a->QueueTail[1]) {',
'                s = a->Queue[1][a->QueueHead[1] % EG_QUEUE];',
'                a->QueueHead[1]++;',
'                have = TRUE;',
'            }',
'        }'
) -join $nl)

$newPicker = (@(
'        /* 0x055E: 3-level priority picker (strictly FIFO within each node so per-node',
'         * SubmissionFenceId monotonicity is mathematically guaranteed):',
'         * - P0: Node 1 (Copy/Paging), burst up to 4 so VidMm never stalls;',
'         * - P1: Node 0 (DWM 3D), burst up to 4 ahead of Node 2 (App 3D Async);',
'         * - P2: Node 2 (App 3D Async). */',
'        if (a->QueueHead[1] != a->QueueTail[1] &&',
'            (a->PagingBurst < 4u ||',
'             (a->QueueHead[0] == a->QueueTail[0] && a->QueueHead[2] == a->QueueTail[2]))) {',
'            s = a->Queue[1][a->QueueHead[1] % EG_QUEUE];',
'            a->QueueHead[1]++;',
'            a->PagingBurst++;',
'            have = TRUE;',
'        } else if (a->QueueHead[0] != a->QueueTail[0] &&',
'                   (a->DwmBurst < 4u || a->QueueHead[2] == a->QueueTail[2])) {',
'            s = a->Queue[0][a->QueueHead[0] % EG_QUEUE];',
'            a->QueueHead[0]++;',
'            a->PagingBurst = 0u;',
'            a->DwmBurst++;',
'            have = TRUE;',
'        } else if (a->QueueHead[2] != a->QueueTail[2]) {',
'            s = a->Queue[2][a->QueueHead[2] % EG_QUEUE];',
'            a->QueueHead[2]++;',
'            a->PagingBurst = 0u;',
'            a->DwmBurst = 0u;',
'            have = TRUE;',
'        } else if (a->QueueHead[1] != a->QueueTail[1]) {',
'            s = a->Queue[1][a->QueueHead[1] % EG_QUEUE];',
'            a->QueueHead[1]++;',
'            a->DwmBurst = 0u;',
'            have = TRUE;',
'        }'
) -join $nl)
$text = Replace-Once $text $oldPicker $newPicker 'EgCompleteOnce 3-level picker'

# 3. Bump build version strings 0x055A -> 0x055E
$text = Replace-Once $text 'dbygpu build=0x055A ' 'dbygpu build=0x055E ' 'debug summary build'
$text = Replace-Once $text 'EgLog("dbygpu v2 Phase 5 driver entry, build", 0x055A);' 'EgLog("dbygpu v2 Phase 5 driver entry, build", 0x055E);' 'DriverEntry build'

[System.IO.File]::WriteAllText($path, $text, $enc)
Write-Output 'Successfully patched trial-055e-nodesplit\kmd\wddm\dbygpu.c for 0x055E!'
