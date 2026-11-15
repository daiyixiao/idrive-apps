// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
#include "resolution_compat.h"

#include <stdio.h>
#include <stdlib.h>

using woc::ResolutionCompat;

static int failures = 0;

static void expect(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

int main()
{
    /* Default declared size 1632x720, no SPS yet: not a fallback. */
    {
        ResolutionCompat rc;
        expect(!rc.known(), "no SPS: not known");
        expect(!rc.old_ios(), "no SPS: not old iOS");
    }

    /* Phone honored the advertised size (iOS 17+): 1632x720 == 1632x720. */
    {
        ResolutionCompat rc;
        rc.observe(1632, 720);
        expect(rc.known(), "honored: known");
        expect(!rc.old_ios(), "honored: not old iOS");
        expect(rc.describe() == "honored 1632x720", "honored: describe");
    }

    /* Old iOS fell back to the IC_HIGH stock preset (1920x900). */
    {
        ResolutionCompat rc;
        rc.observe(1920, 900);
        expect(rc.old_ios(), "1920x900 fallback: old iOS");
        expect(rc.describe() == "old-iOS fallback 1920x900 != 1632x720", "1920x900: describe");
    }

    /* Old iOS fell back to the IC_MID stock preset (1920x720). */
    {
        ResolutionCompat rc;
        rc.set_declared(1920, 720);
        rc.observe(1920, 720);
        expect(!rc.old_ios(), "mid declared == mid preset: honored");
        rc.observe(1920, 900);
        expect(rc.old_ios(), "mid declared, 1920x900 preset: old iOS");
    }

    /* An unreadable SPS size (0 or out of range) is not accused. */
    {
        ResolutionCompat rc;
        rc.observe(0, 0);
        expect(!rc.old_ios(), "0x0: not old iOS (unreadable)");
        rc.observe(5000, 5000);
        expect(!rc.old_ios(), "5000x5000: not old iOS (out of range)");
    }

    /* Reverting tex_size to the old source still works: the declared
     * size comes from the config, not a hard-coded constant. */
    {
        ResolutionCompat rc;
        rc.set_declared(1088, 480);
        rc.observe(1088, 480);
        expect(!rc.old_ios(), "res 1088x480 honored: not old iOS");
        expect(rc.describe() == "honored 1088x480", "res 1088x480: describe");
        rc.observe(1920, 900);
        expect(rc.old_ios(), "res 1088x480, 1920x900 preset: old iOS");
    }

    /* A custom --res the phone honored: no fallback. */
    {
        ResolutionCompat rc;
        rc.set_declared(1280, 720);
        rc.observe(1280, 720);
        expect(!rc.old_ios(), "res 1280x720 honored: not old iOS");
        rc.observe(1920, 900);
        expect(rc.old_ios(), "res 1280x720, 1920x900 preset: old iOS");
    }

    if (failures) {
        fprintf(stderr, "resolution_compat_test: %d failure(s)\n", failures);
        return 1;
    }
    fprintf(stderr, "resolution_compat_test: ok\n");
    return 0;
}
