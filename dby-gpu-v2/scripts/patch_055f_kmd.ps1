$ErrorActionPreference = 'Stop'
$path = 'D:\workbuddy\2026-11-25-22-04-11\native_build\dby-gpu-v2\trial-055f-paging\kmd\wddm\dbygpu.c'
$enc = New-Object System.Text.UTF8Encoding($false)
$text = [System.IO.File]::ReadAllText($path, $enc)
$nl = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }

function Replace-Once([string]$src, [string]$old, [string]$new, [string]$label) {
    $idx = $src.IndexOf($old)
    if ($idx -lt 0) { throw "Pattern not found for $label" }
    if ($src.IndexOf($old, $idx + 1) -ge 0) { throw "Pattern matched multiple times for $label" }
    return $src.Substring(0, $idx) + $new + $src.Substring($idx + $old.Length)
}

# 1. QUERYSEGMENT3 & QUERYSEGMENT4: PagingBufferSegmentId = 0 (CacheCoherent remains 0!)
$oldSeg3 = "        o->NbSegment = 1;" + $nl + "        o->PagingBufferSegmentId = EG_APERTURE_ID;" + $nl + "        o->PagingBufferSize = EG_PAGING_BUF_SIZE;" + $nl + "        o->PagingBufferPrivateDataSize = 0;" + $nl + "        return STATUS_SUCCESS;"
$newSeg3 = "        o->NbSegment = 1;" + $nl + "        o->PagingBufferSegmentId = 0; /* 0x055F: match 6S Pro ddi.c (system memory, CacheCoherent stays 0) */" + $nl + "        o->PagingBufferSize = EG_PAGING_BUF_SIZE;" + $nl + "        o->PagingBufferPrivateDataSize = 0;" + $nl + "        return STATUS_SUCCESS;"
$text = Replace-Once $text $oldSeg3 $newSeg3 'QUERYSEGMENT3 PagingBufferSegmentId'

$oldSeg4 = "        o->NbSegment = 1;" + $nl + "        o->PagingBufferSegmentId = EG_APERTURE_ID;" + $nl + "        o->PagingBufferSize = EG_PAGING_BUF_SIZE;" + $nl + "        o->PagingBufferPrivateDataSize = 0;" + $nl + "        EgLog(""qai segment4 described"", d->Flags.Value);"
$newSeg4 = "        o->NbSegment = 1;" + $nl + "        o->PagingBufferSegmentId = 0; /* 0x055F: match 6S Pro ddi.c (system memory, CacheCoherent stays 0) */" + $nl + "        o->PagingBufferSize = EG_PAGING_BUF_SIZE;" + $nl + "        o->PagingBufferPrivateDataSize = 0;" + $nl + "        EgLog(""qai segment4 described"", d->Flags.Value);"
$text = Replace-Once $text $oldSeg4 $newSeg4 'QUERYSEGMENT4 PagingBufferSegmentId'

# 2. GPUMMUCAPS: ZeroInPteSupported = 1
$oldCaps = "        c->InvalidTlbEntriesNotCached = 1;"
$newCaps = "        c->InvalidTlbEntriesNotCached = 1;" + $nl + "        c->ZeroInPteSupported = 1; /* 0x055F: match 6S Pro ddi.c (EgEncodePte returns 0 for !Valid) */"
$text = Replace-Once $text $oldCaps $newCaps 'GPUMMUCAPS ZeroInPteSupported'

# 3. PAGETABLELEVELDESC: PageTableSegmentId = 0, PagingProcessPageTableSegmentId = 0
$oldPt = "        d->PageTableSegmentId = EG_APERTURE_ID;" + $nl + "        d->PagingProcessPageTableSegmentId = EG_APERTURE_ID;"
$newPt = "        d->PageTableSegmentId = 0; /* 0x055F: match 6S Pro ddi.c */" + $nl + "        d->PagingProcessPageTableSegmentId = 0; /* 0x055F: match 6S Pro ddi.c */"
$text = Replace-Once $text $oldPt $newPt 'PAGETABLELEVELDESC segment ids'

# 4. UpdatePageTable: avoid bumping global ad->Hw.PagingGen for system paging-process updates below ELISH_GPU_VA_MIN
$oldInv = "                if (u->hProcess != NULL) {" + $nl + "                    InterlockedIncrement(&((EG_PROCESS *)u->hProcess)->PagingGen);" + $nl + "                } else {" + $nl + "                    InterlockedIncrement(&ad->Hw.PagingGen);" + $nl + "                }"
$newInv = "                if (u->hProcess != NULL) {" + $nl + "                    InterlockedIncrement(&((EG_PROCESS *)u->hProcess)->PagingGen);" + $nl + "                } else if (u->FirstPteVirtualAddress >= ELISH_GPU_VA_MIN) {" + $nl + "                    InterlockedIncrement(&ad->Hw.PagingGen);" + $nl + "                }"
$text = Replace-Once $text $oldInv $newInv 'UpdatePageTable avoid global PagingGen bump'

# 5. Bump build version strings 0x055E -> 0x055F
$text = Replace-Once $text 'dbygpu build=0x055E ' 'dbygpu build=0x055F ' 'debug summary build'
$text = Replace-Once $text 'EgLog("dbygpu v2 Phase 5 driver entry, build", 0x055E);' 'EgLog("dbygpu v2 Phase 5 driver entry, build", 0x055F);' 'DriverEntry build'

[System.IO.File]::WriteAllText($path, $text, $enc)
Write-Output 'Successfully patched trial-055f-paging\kmd\wddm\dbygpu.c for 0x055F!'
