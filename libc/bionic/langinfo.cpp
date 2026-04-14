/*
 * Copyright (C) 2016 The Android Open Source Project
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *  * Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
 * OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <langinfo.h>

char* nl_langinfo(nl_item item) {
  static constexpr const char* data[] = {
    [CODESET]     = "UTF-8",

    [D_T_FMT]     = "%F %T %z",
    [D_FMT]       = "%F",
    [T_FMT]       = "%T",
    [T_FMT_AMPM]  = "%I:%M:%S %p",

    [AM_STR]      = "AM",
    [PM_STR]      = "PM",

    [DAY_1]       = "Sunday",
    [DAY_2]       = "Monday",
    [DAY_3]       = "Tuesday",
    [DAY_4]       = "Wednesday",
    [DAY_5]       = "Thursday",
    [DAY_6]       = "Friday",
    [DAY_7]       = "Saturday",

    [ABDAY_1]     = "Sun",
    [ABDAY_2]     = "Mon",
    [ABDAY_3]     = "Tue",
    [ABDAY_4]     = "Wed",
    [ABDAY_5]     = "Thu",
    [ABDAY_6]     = "Fri",
    [ABDAY_7]     = "Sat",

    [MON_1]       = "January",
    [MON_2]       = "February",
    [MON_3]       = "March",
    [MON_4]       = "April",
    [MON_5]       = "May",
    [MON_6]       = "June",
    [MON_7]       = "July",
    [MON_8]       = "August",
    [MON_9]       = "September",
    [MON_10]      = "October",
    [MON_11]      = "November",
    [MON_12]      = "December",

    [ABMON_1]     = "Jan",
    [ABMON_2]     = "Feb",
    [ABMON_3]     = "Mar",
    [ABMON_4]     = "Apr",
    [ABMON_5]     = "May",
    [ABMON_6]     = "Jun",
    [ABMON_7]     = "Jul",
    [ABMON_8]     = "Aug",
    [ABMON_9]     = "Sep",
    [ABMON_10]    = "Oct",
    [ABMON_11]    = "Nov",
    [ABMON_12]    = "Dec",

    [ERA]         = "",
    [ERA_D_FMT]   = "",
    [ERA_D_T_FMT] = "",
    [ERA_T_FMT]   = "",

    [ALT_DIGITS]  = "",
    [RADIXCHAR]   = ".",
    [THOUSEP]     = "",

    [YESEXPR]     = "^[yY]",
    [NOEXPR]      = "^[nN]",

    [CRNCYSTR]    = "",
  };
  return const_cast<char*>((item >= CODESET && item <= CRNCYSTR) ? data[item] : "");
}

__strong_alias(nl_langinfo_l, nl_langinfo)
