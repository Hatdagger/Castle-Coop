package io.github.hatdagger.castlecoop;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.util.Log;

/**
 * Install results from Updater, and the restart after an update.
 * - ACTION_STATUS: Android needs the player to confirm, so show its prompt.
 * - MY_PACKAGE_REPLACED: the update is in, so open the launcher again.
 */
public class UpdateReceiver extends BroadcastReceiver {
    static final String ACTION_STATUS = "io.github.hatdagger.castlecoop.UPDATE_STATUS";

    @Override
    public void onReceive(Context context, Intent intent) {
        String action = intent.getAction();
        if (ACTION_STATUS.equals(action)) {
            int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
            if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                Intent confirm = intent.getParcelableExtra(Intent.EXTRA_INTENT);
                if (confirm != null) {
                    confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                    context.startActivity(confirm);
                }
            } else if (status != PackageInstaller.STATUS_SUCCESS) {
                String msg = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
                Log.w("CastleCoop", "update failed: " + status + " " + msg);
                context.getSharedPreferences("castlecoop", Context.MODE_PRIVATE).edit()
                        .putString("update_error", msg != null ? msg : "install failed").commit();
            }
        } else if (Intent.ACTION_MY_PACKAGE_REPLACED.equals(action)) {
            context.getSharedPreferences("castlecoop", Context.MODE_PRIVATE).edit()
                    .putBoolean("just_updated", true).commit();
            try {
                context.startActivity(new Intent(context, LauncherActivity.class)
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            } catch (Exception e) {
                // Some Android versions do not let a receiver open a screen; the launcher icon still works.
                Log.w("CastleCoop", "could not reopen the launcher: " + e);
            }
        }
    }
}
