/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
#ifndef OPALINE_VERSION_H
#define OPALINE_VERSION_H

/*
 * The system's version, shown at boot, by uname() (the release field) and by the shell's help.
 *
 * MAJOR.MINOR.0-eSTAGE[.SUB]: MINOR is the stage being worked on, and the suffix names the last stage
 * or sub-stage finished. Every stage and every sub-stage changes it when it is done:
 *   E7 done                 0.7.0-e7
 *   E8.3 done (E8 going on) 0.8.0-e8.3
 *   E8 done                 0.8.0-e8
 *   E9.1 done               0.9.0-e9.1
 * A fix sub-stage of an earlier stage done later (E7.13 during E8, say) names itself: 0.8.0-e7.13.
 */
#define OPALINE_VERSION "0.8.0-e8.3"

#endif
