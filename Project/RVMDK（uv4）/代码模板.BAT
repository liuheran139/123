SET PATH=C:\Keil_v5\ARM\ARMCC\Bin;D;D:\LenovoSoftstore\Install\WorkBuddy\versions\5.13.1\resources\app.asar.unpacked\cli\vendor\sandbox-center-runtime-kit\shim\safe-bin;C:\Users\13914\.workbuddy\binaries\node\versions\22.23.4-6;C:\Users\13914\.workbuddy\binaries\node\versions\.locks;C:\Users\13914\.workbuddy\binaries\python\versions\3.13.12;C:\Users\13914\.workbuddy\binaries\node\cli-connector-packages;C:\Users\13914\.workbuddy\binaries\python\envs\default\Scripts;C:\Users\13914\.workbuddy\external-packages\pdf-cli;D;D:\LenovoSoftstore\Install\WorkBuddy\versions\5.13.1\resources\app.asar.unpacked\cli\vendor\sandbox-center-runtime-kit\shim\safe-bin;D:\LenovoSoftstore\Install\WorkBuddy\versions\5.13.1\resources\vendor\PortableGit\mingw64\bin;D:\LenovoSoftstore\Install\WorkBuddy\versions\5.13.1\resources\vendor\PortableGit\usr\bin;C:\Users\13914\bin;D:\LenovoSoftstore\Install\WorkBuddy\versions\5.13.1\resources\app.asar.unpacked\cli\vendor\sandbox-center-runtime-kit\shim\safe-bin;C:\Users\13914\.workbuddy\plugins\cache\workbuddy-builtin\weixinpay\1.11.107\bin;C:\Users\13914\.workbuddy\binaries\node\versions\22.23.4-6;C:\Users\13914\.workbuddy\binaries\node\versions\.locks;C:\Users\13914\.workbuddy\binaries\python\versions\3.13.12;C:\Users\13914\.workbuddy\binaries\node\cli-connector-packages;C:\Users\13914\.workbuddy\binaries\python\envs\default\Scripts;C:\Users\13914\.workbuddy\external-packages\pdf-cli;C:\Users\13914\.workbuddy\binaries\node\versions\22.23.4-6;C:\Users\13914\.workbuddy\binaries\node\versions\.locks;C:\Windows\system32;C:\Windows;C:\Windows\System32\Wbem;C:\Windows\System32\WindowsPowerShell\v1.0\;C:\Windows\System32\OpenSSH\;C:\Program Files (x86)\NVIDIA Corporation\PhysX\Common;C:\Program Files\NVIDIA Corporation\NVIDIA NvDLISR;C:\WINDOWS\system32;C:\WINDOWS;C:\WINDOWS\System32\Wbem;C:\WINDOWS\System32\WindowsPowerShell\v1.0\;C:\WINDOWS\System32\OpenSSH\;C:\Program Files\dotnet\;D:\Microsoft VS Code\bin;D:\Microsoft VS Code\bin\copilot-shim;D:\Git\cmd;C:\Users\13914\AppData\Local\Microsoft\WindowsApps;C:\Users\13914\.workbuddy\binaries\PortableGit\versions\1.3.0\bin;C:\Users\13914\.workbuddy\binaries\PortableGit\versions\1.3.0\usr\bin
SET ARMCC5_ASMOPT=--diag_suppress=9931
SET ARMCC5_CCOPT=--diag_suppress=9931
SET ARMCC5_LINKOPT=--diag_suppress=9931
SET CPU_TYPE=STM32F103ZE
SET CPU_VENDOR=STMicroelectronics
SET UV2_TARGET=´úÂëÄ£°å
SET CPU_CLOCK=0x00B71B00
"C:\Keil_v5\ARM\ARMCC\Bin\ArmAsm" --Via "..\..\output\startup_stm32f10x_hd._ia"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\core_cm3.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\system_stm32f10x.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\misc.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\stm32f10x_gpio.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\stm32f10x_rcc.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\stm32f10x_tim.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\stm32f10x_exti.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\stm32f10x_exti_1.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\main.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmCC" --Via "..\..\output\stm32f10x_it.__i"
"C:\Keil_v5\ARM\ARMCC\Bin\ArmLink" --Via "..\..\Output\Hex_ZH.lnp"
"C:\Keil_v5\ARM\ARMCC\Bin\fromelf.exe" "..\..\Output\Hex_ZH.axf" --i32combined --output "..\..\Output\Hex_ZH.hex"
