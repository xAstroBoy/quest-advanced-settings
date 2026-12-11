package com.xastroboy.questadvancedsettings;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

/** Restarts the auto RAM optimizer after a reboot if it was switched on. */
public final class BootReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context c, Intent in) {
        if (Intent.ACTION_BOOT_COMPLETED.equals(in.getAction()) || Intent.ACTION_MY_PACKAGE_REPLACED.equals(in.getAction()))
            OptimizerService.sync(c);
    }
}
