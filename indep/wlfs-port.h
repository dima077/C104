/*
 *                      Copyright 2000-2008
 *                    Green Hills Software, Inc.
 *
 *    This program is the property of Green Hills Software, Inc,
 *    its contents are proprietary information and no part of it
 *    is to be disclosed to anyone except employees of Green Hills
 *    Software, Inc., or as agreed in writing signed by the President
 *    of Green Hills Software, Inc.
 *
 */

#ifndef I_WLFS_PORT_H_
#define I_WLFS_PORT_H_

#ifndef INLINE
# if defined(__GNUC__) && defined(__APPLE__)
#  define INLINE inline
# elif defined(__ghs__) || defined(__GNUC__)
#  define INLINE __inline
# else
#  error set up INLINE for your system
# endif
#endif

#if defined(__ghs__)
# define WLFS_ALIGN_FOR_TYPE(t)	__ALIGNOF__(t)
# define WLFS_MAXIMUM_ALIGNMENT	__ghs_alignment
#elif defined(__GNUC__)
# define WLFS_ALIGN_FOR_TYPE(t)	__alignof__(t)
# ifndef WLFS_MAXIMUM_ALIGNMENT
#  error WLFS_MAXIMUM_ALIGNMENT must be defined appropriately for your system.
# endif
#else
# ifndef WLFS_MAXIMUM_ALIGNMENT
#  error WLFS_MAXIMUM_ALIGNMENT must be defined appropriately for your system.
# endif
# define WLFS_ALIGN_FOR_TYPE(t) WLFS_MAXIMUM_ALIGNMENT
#endif

#if defined(__INTEGRITY)

#include <INTEGRITY.h>
#include <bsp.h>

typedef Boolean fdbool;
typedef LocalMutex wlfs_mutex;

static INLINE wlfs_mutex wlfs_mutex_create(void)
{
    LocalMutex ret;
    
    CheckSuccess(CreateLocalMutex(&ret));
    return ret;
}

static INLINE void wlfs_mutex_acquire(wlfs_mutex *mutex)
{
    CheckSuccess(WaitForLocalMutex(*mutex));
}

static INLINE void wlfs_mutex_release(wlfs_mutex *mutex)
{
    CheckSuccess(ReleaseLocalMutex(*mutex));
}

static INLINE void wlfs_mutex_destroy(wlfs_mutex mutex)
{
    CheckSuccess(CloseLocalMutex(mutex));
}

extern Boolean wlfs2_print_format_message(const char* str);
#pragma weak wlfs2_print_format_message

static INLINE int wlfs_printf(const char* format, ...)
{
    char buf[256];
    int ret;
    va_list vlist;
    va_start(vlist, format);
    ret = vsnprintf(buf, 256, format, vlist);
    va_end(vlist);
    if(!wlfs2_print_format_message || !wlfs2_print_format_message(buf))
        consolestring(buf);
    return ret;
}
static INLINE int wlfs_dbprintf(const char* format, ...)
{
    char buf[256];
    int ret;
    va_list vlist;
    va_start(vlist, format);
    ret = vsnprintf(buf, 256, format, vlist);
    va_end(vlist);
    dbstring(buf);
    return ret;
}

#if defined(CHECKED_BUILD)
# define WlfsAssert(x) WlfsAssertHelper((Boolean)(x), #x, __FILE__, __LINE__)
static INLINE void WlfsAssertHelper(Boolean x, const char* str,
				    const char* file, int line)
{
    if(!x) {
	wlfs_dbprintf("Failed WLFS assertion (%s) (%s:%d)\n", str, file, line);
	if (CurrentTask()) {
	    if (HaltTask(CurrentTask()) != Success)
		/* Force a fatal hardware exception.			      */
		__Die();
	} else {
#ifdef INTERRUPT_Panic
	    INTERRUPT_Panic();
#endif
	    while (1) ;
	}
    }
}
#else
# define WlfsAssert(x)	((void)(x))
#endif

#elif defined(__linux__) || defined(__APPLE__)

#define DIM(a) (sizeof(a) / (sizeof(*(a))))

#include <strings.h>
#include <stdint.h>

#ifndef false
# ifdef __cplusplus
typedef bool fdbool;
# else
enum fdbool_enum {
    false = 0,
    true = 1
};

typedef unsigned int fdbool;
typedef uintptr_t	Address;
typedef unsigned long	Value;
typedef   signed long	SignedValue;
# endif
#endif

/* Don't support threading in simulated environments */
typedef fdbool wlfs_mutex;

#if defined(CHECKED_BUILD)
# include <assert.h>
# define WlfsAssert(x)	assert(x)
#else
# define WlfsAssert(x)	((void)(x))
#endif

static INLINE wlfs_mutex wlfs_mutex_create(void)
{
    return true;
}

static INLINE void wlfs_mutex_acquire(wlfs_mutex *mutex)
{
    WlfsAssert(*mutex == true);
    *mutex = false;
}

static INLINE void wlfs_mutex_release(wlfs_mutex *mutex)
{
    WlfsAssert(*mutex == false);
    *mutex = true;
}

static INLINE void wlfs_mutex_destroy(wlfs_mutex mutex)
{
    WlfsAssert(mutex == true);
}

#include <stdio.h>

#define wlfs_printf	printf
#if defined(CHECKED_BUILD)
# define wlfs_dbprintf	printf
#else
# define wlfs_dbprintf(...) do {} while (0);
#endif

#elif defined(__UVELOSITY)
#include <wlfs-port-uvelosity.h>
#else
# error fill out porting layer for your environment
#endif

#include <assert.h>

static INLINE int ffsul(unsigned long a)
{
#if defined(__ghs__)
    extern unsigned int __CLZ32(unsigned int);
    extern unsigned int __CLZ64(unsigned long long);
    
    if (sizeof(a) == sizeof(uint32_t))
	return (32 - __CLZ32((a) ^ ((a) & ((a) - 1))));
    else if (sizeof(a) == sizeof(uint64_t))
	return (64 - __CLZ64((a) ^ ((a) & ((a) - 1))));
    else
	assert(0);

    return 0;
#elif defined(__APPLE__) || defined(__linux__)
    return ffs((int)a);
#else
# error provide an implementation of ffsul()
#endif
}

static INLINE int ffsull(unsigned long long a)
{
#if defined(__ghs__)
    extern unsigned int __CLZ32(unsigned int);
    extern unsigned int __CLZ64(unsigned long long);
    
    if (sizeof(a) == sizeof(uint32_t))
	return (32 - __CLZ32((a) ^ ((a) & ((a) - 1))));
    else if (sizeof(a) == sizeof(uint64_t))
	return (64 - __CLZ64((a) ^ ((a) & ((a) - 1))));
    else
	assert(0);

    return 0;
#elif defined(__APPLE__) || defined(__linux__)
    if (sizeof(a) == sizeof(unsigned long))
	return ffsul(a);
    else if (sizeof(a) == 2 * sizeof(unsigned long)) {
	int ret;

	ret = ffsul((unsigned long)(a >> 32));
	if (!ret) {
	    ret = ffsul((unsigned long)(a & ((1ull << 32) - 1)));
	} else {
	    ret += 32;
	}
	return ret;
    } else
	assert(0);

    return 0;
#else
# error provide an implementation of ffsull()
#endif
}

/* Templates would be nice for this but the use of C++ is being avoided for many
 * other good reasons. */
#define MAKE_MIN(T, P) static INLINE T P##_min(T a, T b) { return (a < b) ? a : b; }
#define MAKE_MAX(T, P) static INLINE T P##_max(T a, T b) { return (a > b) ? a : b; }

MAKE_MIN(size_t, sz)
MAKE_MAX(size_t, sz)

#endif
