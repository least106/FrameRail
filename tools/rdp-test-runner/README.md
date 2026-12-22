# 本机 RDP 桌面测试

用工作桌面的 PowerShell 启动一个已登记的测试套件。窗口和鼠标操作发生在选定的 RDP 会话，结果、截图和日志按任务 ID 保存。两个项目共用同一个执行器。FrameRai 的原有日常入口仍可使用。

## 安装和登记项目

使用 Windows 10／Windows Server 2016 或更高版本及 Windows PowerShell 5.1。主机须已提供一个登录、解锁的 RDP 桌面。需要截图时保持远程桌面可绘制，可以先运行带绘制探针的套件。构建独立窗口示例还需 Visual C++ Build Tools 和 Windows SDK。

在工具源码目录运行下列示例。部署者选择现有的可信 NTFS 父目录和全新的安装目录，并具有在那里写入和注册交互任务的权限。`$target` 是运行测试的账号，`$sender` 是发起测试的账号。示例采用同一账号的两个会话；专用测试账号可单独指定。每份安装服务一个目标账号，该账号可以有多个活动 RDP 会话。

~~~powershell
$target = [Security.Principal.WindowsIdentity]::GetCurrent().Name
$sender = $target
$install = 'C:\TestTools\RdpRunner'
$staging = 'C:\TestSnapshots'
.\Install-Runner.ps1 -InstallRoot $install -TaskName DesktopTests-Local -TargetUser $target -Submitter $sender

$sample = .\projects\desktop-sample\New-Snapshot.ps1 -Destination "$staging\sample-v1"
& "$install\Register-Project.ps1" -Manifest $sample -Submitter $sender
$qt = .\projects\framerai\New-Snapshot.ps1 -DeployedRoot 'E:\FrameRaiTest' -Destination "$staging\framerai-v1"
& "$install\Register-Project.ps1" -Manifest $qt -Submitter $sender
Set-Alias rdp-test "$install\rdp-test.ps1"
~~~

安装脚本只创建指定名称的新任务，使用最低权限的交互令牌和保留给该安装的目录。部署者和系统管理员维护执行脚本、清单与快照。提交账号可向自己的收件箱发布文件，目标账号可写任务结果。同一安装下登记的账号均可读取结果文件。安装用户兼任提交者时仍持有其部署权限。同一 Windows SID 的两个桌面共享文件权限。使用不同信任级别的部署时，应分别选择受保护的父目录和账号。日常运行无需密码，也无需提升权限。

登记时复制清单所在的**整个目录**，请先准备只含测试入口和所需运行库的专用快照。复制后根据相对路径及文件内容生成 SHA-256 标识。替换项目时重新准备快照，再用 `Register-Project.ps1 -Replace` 登记。已提交任务绑定原标识，执行前遇到另一版本会返回环境错误。旧快照和失败现场保留供核查。

FrameRai 的 `smoke` 运行 QtTest 的 `checkboxPixels`，保留八种状态的报告和截图。`dropdowns` 按 Qt 控件名核对含预览色彩在内的 11 个下拉框的关闭、悬停、焦点、禁用和展开状态。套件使用快照里的 `ffprobe.exe` 和合成音频 `.deps/prototype/s3.wav` 填充编辑器的音频选项。从 FrameRai 源码构建后打包时，可指定 `-DeployedRoot <源码根目录> -BuildDirectory .deps/build/prototype`。合成素材由 FrameRai 的 `scripts/New-PrototypeFixtures.ps1` 生成。

## 运行与取回结果

~~~powershell
rdp-test sessions
rdp-test probe --session 2
rdp-test run --project desktop-sample --suite smoke
rdp-test run --project $qt --suite smoke --session 2
$dropdowns = rdp-test run --project framerai --suite dropdowns --session 2 | ConvertFrom-Json
.\tests\Confirm-DesktopResult.ps1 -JobDirectory $dropdowns.jobDirectory

$job = rdp-test run --project desktop-sample --suite smoke --wait 0 | ConvertFrom-Json
rdp-test status $job.id
rdp-test cancel $job.id
~~~

会话号请从当前枚举结果选取。默认从已注册目标账号选择唯一的活动 RDP，并排除来源桌面、物理控制台与会话 0。多个候选时错误列出账号和会话号。已身处 RDP 的提交者只有在套件清单允许 `allowCurrent` 且显式传入本会话号时才能在当前 RDP 运行。FrameRai 套件要求另一个会话。基础 `probe` 检查实际身份、WTS 状态、Default 输入桌面及回传路径。清单中的 `desktopProbe` 还会绘制两个色块，检查屏幕捕获和控件命中。

`run` 默认最多等待 1,800 秒。`--wait 0` 异步返回，正数限制本次等待时长。等待到期的 CLI 返回 3，同时输出任务 ID 和 `waitExpired`。此时可以重新查询或取消。命令向 stdout 输出 JSON，提交的任务 ID 同时写入 stderr。在任意 PowerShell 窗口都可以使用安装目录中的入口按 ID 查询自己提交的任务。

在 `queued` 和 `running` 后，终态有 `passed`、`testFailed`、`environmentFailed`、`timedOut`、`cancelled`。运行时超时为 124，取消为 125，普通测试失败保留用例退出码。应结合 `state` 和 `processExitCode` 解读。桌面忙时第二个任务得到 `environmentFailed` 和 `reason=busy`。执行器在启动探针和套件进程前各自复核会话，随后监测整个 Windows Job Object，等子孙进程退出后发布结果。任务取消或桌面失效会终止该任务的进程树。

如果 Windows 在断开连接时撤销整个会话，执行器可能来不及写终态。`status` 核对计划任务实例、受保护的启动记录、互斥文件和 WTS 状态后，保存一份 `environmentFailed` 观察结果。它保留实际启动身份和已落盘的产物，原进程退出码留空，结束时间标明为观察时刻。普通提交者没有结果目录写权限时，观察回执保存在自己的收件箱，文件名为 `<id>.recovered.json`。

`jobDirectory` 指向本次任务的目录。顶层 `result.json` 记录提交者、实际账号、会话、快照、退出码和产物清单；`stdout.txt`、`stderr.txt` 保留程序输出。`output\` 存放套件自己的报告与截图。`probe\` 存放可选绘制探针的截图及日志。缺少声明的产物会使原本退出 0 的测试失败。

## 接入自己的桌面项目

参考 [独立窗口清单](projects/desktop-sample/desktop-tests.json) 和 [FrameRai 清单](projects/framerai/desktop-tests.json)。清单格式为版本 1，项目名与套件名使用字母、数字、下划线和连字符。`executable` 指向快照内的 EXE 或 PowerShell 5.1 脚本。`workingDirectory` 使用相对目录或 `.`，`arguments` 是字符串数组，`timeoutSeconds` 是 1 至 86400 的整数，`artifacts` 列出相对于本次输出目录的文件。

子进程会收到 `RDP_TEST_OUTPUT`、`RDP_TEST_JOB_ID` 和 `RDP_TEST_SESSION_ID`。清单的 `environment` 支持 `{snapshot}` 和 `{output}`，独立的参数字符串也能使用 `{output}`。项目可通过 `argumentOverrides` 开放指定位置和允许值，例如恢复测试的 `--set behavior=finish`。执行端始终按本机登记的项目、套件和提交 SID 核对清单，命令行提供清单路径时也需与登记副本一致。[参数覆盖示例](tests/recovery/desktop-tests.json)

调度使用 Windows Task Scheduler 的 `RunEx`，将一次性任务 ID 传给固定的执行脚本，并指定当前观察到的会话 ID 和用户 SID。计划任务允许多个实例，以便不同 RDP 同时工作；同一桌面的并发由执行器互斥控制。[微软 RunEx 文档](https://learn.microsoft.com/en-us/windows/win32/api/taskschd/nf-taskschd-iregisteredtask-runex) · [任务实例策略](https://learn.microsoft.com/en-us/windows/win32/taskschd/tasksettings-multipleinstances)

## 回归与卸载

下列回归在 Windows PowerShell 5.1 中执行。前四项仅运行无界面检查。恢复测试要求先登记自带的 `tests\recovery\desktop-tests.json`，并从工作桌面指定已验证的独立 RDP 会话。

~~~powershell
.\tests\Test-JobProcess.ps1
.\tests\Test-Worker.ps1
.\tests\Test-Registration.ps1
.\tests\Test-StatusRecovery.ps1
& "$install\Register-Project.ps1" -Manifest .\tests\recovery\desktop-tests.json -Submitter $sender
.\tests\Test-Recovery.ps1 -InstallRoot $install -SessionId 2
rdp-test run --project desktop-sample --suite failure-evidence
~~~

`failure-evidence` 点击按钮后故意触发断言。用 `tests\Confirm-DesktopResult.ps1 -JobDirectory <本次任务目录>` 核对报告和截图。验证工作桌面输入隔离时，由操作者在工作窗口持续输入，同时从工作桌面运行下面的入口。两个项目会轮流使用 RDP；40 秒采样对照每次任务、前台会话与输入活动计数。采样器不获取键值或窗口标题，操作者检查输入完整性。

~~~powershell
$evidence = Join-Path $PWD '.deps\acceptance'
.\tests\Test-InputIsolation.ps1 -InstallRoot $install -SessionId 2 -OutputDirectory $evidence
~~~

锁屏与断开分两轮操作。每轮先运行 `Arm` 并取得任务 ID，待子进程就绪，再手动锁定**测试 RDP** 或断开其客户端连接。保持该状态执行 `Check`，随后解锁或重连并运行 `Restored`。断开一轮将 `-Expected Lock` 改成 `-Expected Disconnect`。重新连接后的会话号发生变化时，用 `-SessionId` 指定新的合格目标。

~~~powershell
$arm = .\tests\Test-DesktopLoss.ps1 -Action Arm -InstallRoot $install -SessionId 2 -OutputDirectory $evidence | ConvertFrom-Json
.\tests\Test-DesktopLoss.ps1 -Action Check -Expected Lock -InstallRoot $install -JobId $arm.id -OutputDirectory $evidence
.\tests\Test-DesktopLoss.ps1 -Action Restored -InstallRoot $install -JobId $arm.id -OutputDirectory $evidence
~~~

卸载时先等待已提交任务结束，由部署者执行安装目录中的 `Remove-RunnerTask.ps1`。它核对注册动作和活动实例后移除本工具的任务。结果、旧快照和安装目录保留，可在核对路径和备份所需证据后手动清理。

## 当前验证范围

2026-11-28 在同账号的两个 Windows 会话验收。操作者在工作桌面连续输入，RDP 中两个项目各执行四次。40 秒内 367 次采样的前台窗口相同，操作者确认文字完整、焦点和鼠标正常。故意触发的桌面断言保留了变绿的点击标记和失败报告。并发、取消、父进程先退出、运行超时和新任务重试均通过。

手动断开导致原 RDP 会话消失，原计划任务和挂起子进程均已退出。`status` 恢复了带有原身份、日志和产物的环境失败回执，同一快照在新会话号下重跑通过。锁屏拒绝已有模拟回归，本机真实锁屏尚待验证。不同提交与执行账号的回执分支通过模拟测试，真实桌面验收使用同一账号。[原始项目规划](项目规划.md)
