using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Linq;
using System.Security.Principal;
using System.Windows;

namespace SwitchWakerHD.Installer;

public partial class App : Application
{
    protected override void OnStartup(StartupEventArgs e)
    {
        // app.manifest asks for elevation; this only trips if that was bypassed. Ask for it here, with the same
        // arguments (-ForceUpdateCheck), instead of telling the player to relaunch by hand, which loses them.
        if (!new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator))
        {
            if (Elevate(e.Args))
            {
                Shutdown(0);
                return;
            }
            MessageBox.Show(Str.Get("err_not_admin"), Str.Get("title"), MessageBoxButton.OK, MessageBoxImage.Warning);
            Shutdown(1);
            return;
        }
        // -ForceUpdateCheck: the update card on the welcome page, even from a local source checkout (testing).
        EngineBase.ParseArgs(e.Args);
        base.OnStartup(e);
    }

    // Starts this .exe again through UAC (the prompt's Yes) with the same arguments; false when the player says no.
    static bool Elevate(string[] args)
    {
        try
        {
            var psi = new ProcessStartInfo(Environment.GetCommandLineArgs()[0]) { UseShellExecute = true, Verb = "runas" };
            psi.Arguments = string.Join(" ", args.Select(a => "\"" + a.Replace("\"", "\\\"") + "\""));
            Process.Start(psi);
            return true;
        }
        catch (Exception ex) when (ex is Win32Exception || ex is InvalidOperationException) { return false; }
    }
}
