/* Host-only shim for the production page table builder and firmware walker. */
#pragma once
#include <string.h>
typedef unsigned char BOOLEAN, UCHAR;
typedef char CHAR;
typedef unsigned long ULONG;
typedef unsigned long long ULONG64, ULONGLONG;
typedef void VOID, *PVOID;
typedef struct { long long QuadPart; } PHYSICAL_ADDRESS;
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096u
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define RtlCopyMemory memcpy
#define KeStallExecutionProcessor(t) ((void)(t))
#define KeMemoryBarrier() ((void)0)
#define READ_REGISTER_ULONG(p) (*(p))
#define WRITE_REGISTER_ULONG(p,v) (*(p)=(v))
#define READ_REGISTER_ULONG64 READ_REGISTER_ULONG
#define WRITE_REGISTER_ULONG64 WRITE_REGISTER_ULONG
