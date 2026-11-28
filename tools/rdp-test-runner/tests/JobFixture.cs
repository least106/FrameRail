using System;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Text;
using System.Threading;

internal static class JobFixture
{
    private static int Main(string[] args)
    {
        if (args[0] == "child")
        {
            File.WriteAllText("child.tmp", Process.GetCurrentProcess().Id.ToString());
            File.Move("child.tmp", "child.ready");
            Stopwatch watch = Stopwatch.StartNew();
            while (!File.Exists("release"))
            {
                if (watch.ElapsedMilliseconds > 30000) return 90;
                Thread.Sleep(10);
            }
            File.WriteAllText("child.done", "ok");
            return 0;
        }
        if (args[0] == "parent")
        {
            ProcessStartInfo child = new ProcessStartInfo(Assembly.GetExecutingAssembly().Location, "child");
            child.UseShellExecute = false;
            child.CreateNoWindow = true;
            using (Process started = Process.Start(child)) { }
            return 37;
        }
        Console.WriteLine("out:" + Environment.GetEnvironmentVariable("RDP_TEST_JOB_FIXTURE"));
        Console.Error.WriteLine("err:" + args.Length);
        string[] encoded = Array.ConvertAll(args, s => Convert.ToBase64String(Encoding.UTF8.GetBytes(s)));
        File.WriteAllLines("received.txt", encoded);
        return 17;
    }
}
