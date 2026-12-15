package dev.nfs3hp.port;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.os.Build;
import android.widget.Toast;

/**
 * Android's installer's answer to AppUpdater.install: the confirmation the
 * player has to see, shown; a failure, said.  On success Android replaces the
 * app and its processes end, so nothing is left to do here.
 */
public final class UpdateInstallReceiver extends BroadcastReceiver
{
    @Override
    @SuppressWarnings("deprecation")
    public void onReceive(Context context, Intent intent)
    {
        int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (status == PackageInstaller.STATUS_PENDING_USER_ACTION)
        {
            Intent confirm = Build.VERSION.SDK_INT >= 33
                ? intent.getParcelableExtra(Intent.EXTRA_INTENT, Intent.class)
                : (Intent) intent.getParcelableExtra(Intent.EXTRA_INTENT);
            if (confirm != null)
            {
                confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                context.startActivity(confirm);
            }
            return;
        }
        if (status == PackageInstaller.STATUS_SUCCESS || status == PackageInstaller.STATUS_FAILURE_ABORTED)
            return;
        String message = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
        AppLog.w("UpdateInstall", "Install failed: " + status + " " + message);
        Context strings = LocaleHelper.wrap(context);
        Toast.makeText(context, strings.getString(R.string.update_failed,
            message != null ? message : String.valueOf(status)), Toast.LENGTH_LONG).show();
    }
}
