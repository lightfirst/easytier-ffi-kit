# 提交说明：RPCSX Android 内置 EasyTier 组网

用于向 [lightfirst/easytier-ffi-kit](https://github.com/lightfirst/easytier-ffi-kit) 提交本次改动。
下面给出可直接复制的提交标题、Commit message 与 PR 描述，并附建议的仓库落位。

---

## 一句话总结

为 rpcsx-ui-android 内置 EasyTier 组网：`libeasytier_ffi.so` 随 APK 打包、由 `VpnService` 的 TUN 接入虚拟网络，支持 DHCP 自动分配地址与常用的节点行为开关，用户无需再安装 EasyTier App。

---

## 提交标题

- 中文：`新增 RPCSX Android 集成参考：libeasytier_ffi.so 随 APK 打包 + VpnService TUN 组网`
- English：`reference/android: add RPCSX integration (packaged libeasytier_ffi.so + VpnService TUN)`

---

## Commit message（中文，可直接 `git commit -F`）

```text
新增 RPCSX Android 集成参考：libeasytier_ffi.so 随 APK 打包 + VpnService TUN 组网

为 PS3 模拟器 RPCSX 的 Android 客户端内置 EasyTier 组网能力，玩家在应用内
即可创建/加入虚拟局域网进行 PS3 局域网联机，无需另装 EasyTier App。

构建与打包
- 新增 scripts/build-easytier.sh：从固定的 EasyTier commit
  (d6a1b6dc5cd66d6fba2771df81a75519587085f5) 构建 easytier-ffi 的 cdylib，
  产出 app/src/main/jniLibs/<abi>/libeasytier_ffi.so（arm64-v8a、x86_64），
  由 AGP 自动打包进 APK；仅启用 c-abi，不引入 ffi-dataplane 用户态协议栈。
- 使用 NDK 29.0.13113456（与 app 的 ndkVersion 一致）、platform 29；
  链接追加 -Wl,-z,max-page-size=16384，兼容 Android 15 的 16KB 页设备。

加载方式
- JNI 桥不再静态链接 FFI，首次调用时 dlopen("libeasytier_ffi.so") + dlsym
  解析 10 个 C ABI 符号（parse_config、run_network_instance、
  retain/delete_network_instance、list_instance、collect_network_infos、
  set_tun_fd、call_json_rpc、get_error_msg、free_string）。
- 库缺失时应用仍可安装和启动，只在使用组网时抛出带 dlerror/EasyTier 错误
  信息的 IllegalStateException；RTLD_LOCAL 避免与模拟器自身的 .so 符号冲突。

组网与配置
- VpnService 创建 TUN，并通过 set_tun_fd 交给 EasyTier 实例；只路由虚拟子网
  和节点通告的代理子网，不接管默认路由，EasyTier 的公网连接仍走物理网络。
- 表单生成 EasyTier TOML：支持 DHCP（dhcp = true 并省略 ipv4）或固定 IPv4；
  虚拟 IP 从 collect_network_infos 读取，两种模式共用同一条建隧流程。
- 新增开关：开启延迟优先 (latency_first)、禁用 P2P (disable_p2p)、
  禁用 TCP 打洞 (disable_tcp_hole_punching)、禁用 UDP 打洞
  (disable_udp_hole_punching)、禁用 UPnP (disable_upnp)、
  仅使用物理网卡 (bind_device)。
- 移除“加密流量”“路由节点的子网代理”开关，以及共享子网
  ([[proxy_network]]) 配置入口。

运行与状态
- 启动时轮询 collect_network_infos（400ms 间隔，最长 30s）等待虚拟地址，
  建立 TUN 后最多等待 5s 确认交接成功，失败则停止服务并删除实例。
- 设置页每 2s 刷新状态，显示虚拟 IP、节点数与错误信息；支持随应用启动。
- Android 14+ 使用 foregroundServiceType="specialUse" 并声明子类型。

工程配套
- 补充 ProGuard keep 规则、中英文文案、README/CHANGELOG 与 docs/EASYTIER.md。
- GitHub Actions 安装 Rust、cargo-ndk、protoc 与 NDK，并在 Gradle 之前执行
  构建脚本；jniLibs 下的 .so 加入 .gitignore。
```

---

## English commit message

```text
reference/android: add RPCSX integration (packaged libeasytier_ffi.so + VpnService TUN)

Embed EasyTier networking in the RPCSX Android client so players can join a
virtual LAN for PS3 LAN play without installing the EasyTier app.

Build and packaging
- Add scripts/build-easytier.sh: builds the easytier-ffi cdylib from a pinned
  upstream commit (d6a1b6dc5cd66d6fba2771df81a75519587085f5) into
  app/src/main/jniLibs/<abi>/libeasytier_ffi.so (arm64-v8a, x86_64); AGP
  packages it into the APK. Only the c-abi feature is enabled, so the
  ffi-dataplane user-space stack is not pulled in.
- Use NDK 29.0.13113456 (matching the app's ndkVersion) and platform 29, and
  link with -Wl,-z,max-page-size=16384 for 16 KB page devices on Android 15+.

Loading
- The JNI bridge dlopen()s libeasytier_ffi.so and resolves the 10 C ABI
  symbols on first use instead of linking at build time. The app still
  installs and boots without the library and only throws an
  IllegalStateException (carrying dlerror or EasyTier's error buffer) when
  networking is actually used. RTLD_LOCAL keeps EasyTier's symbols out of the
  global namespace.

Networking and configuration
- A VpnService owns the TUN and hands its descriptor to the instance with
  set_tun_fd. Only the virtual subnet and peer-advertised proxy subnets are
  routed, so the default route stays on the physical network.
- The settings form renders EasyTier TOML with either DHCP (dhcp = true, ipv4
  omitted) or a fixed IPv4 address; the tunnel is always built from the
  address reported by collect_network_infos.
- Add toggles for latency_first, disable_p2p, disable_tcp_hole_punching,
  disable_udp_hole_punching, disable_upnp and bind_device.
- Remove the "enable encryption" and "route peer proxy subnets" switches and
  the subnet-sharing ([[proxy_network]]) configuration.

Runtime
- Startup polls collect_network_infos (400 ms, up to 30 s) for a virtual
  address, then waits up to 5 s for the TUN hand-off and rolls back by
  stopping the service and deleting the instance on failure.
- The settings screen refreshes status every 2 s and shows the virtual IP,
  peer count and errors; an optional toggle connects on app launch.
- Android 14+ uses foregroundServiceType="specialUse" with a declared subtype.

Project plumbing
- Add ProGuard keep rules, en/zh-CN strings, README/CHANGELOG entries and
  docs/EASYTIER.md; CI installs Rust, cargo-ndk, protoc and the NDK and runs
  the build script before Gradle; jniLibs .so files are git-ignored.
```

---

## PR 描述（中文）

### 背景

RPCSX 需要 PS3 局域网联机能力，但手机通常不在同一物理网络。EasyTier 可以用虚拟局域网把玩家连到一起，此前的做法要求用户额外安装 EasyTier App 并手动配置，门槛较高。

### 方案

把 EasyTier 的 `easytier-ffi` C ABI 直接编进 APK：

1. **构建**：`scripts/build-easytier.sh` 在固定的上游 commit 上构建 `cdylib`，输出到 `app/src/main/jniLibs/<abi>/libeasytier_ffi.so`，AGP 自动打包。
2. **加载**：C++ JNI 桥在首次调用时 `dlopen` + `dlsym` 解析符号，不做链接期依赖，因此缺少该库的构建仍可安装运行。
3. **组网**：`EasyTierVpnService` 用 `VpnService` 建 TUN，通过 `set_tun_fd` 交给原生实例；只把虚拟子网（及节点代理子网）加入路由，不接管默认路由。
4. **配置**：`EasyTierConfig` 把表单渲染成 EasyTier TOML，支持 DHCP 或固定 IPv4，并暴露常用的节点行为开关。
5. **状态**：轮询 `collect_network_infos` 获取虚拟 IP、节点数和错误，驱动界面显示与失败回滚。

### 变更清单（相对 rpcsx-ui-android）

| 类别 | 文件 |
| --- | --- |
| 新增 | `scripts/build-easytier.sh`、`app/src/main/cpp/easytier/jni/easytier_jni.cpp`、`app/src/main/java/net/rpcsx/easytier/{EasyTierConfig,EasyTierController,EasyTierNative,EasyTierVpnService}.kt`、`app/src/main/java/net/rpcsx/ui/settings/EasyTierSettingsScreen.kt`、`app/src/test/java/net/rpcsx/EasyTierConfigTest.kt`、`docs/EASYTIER.md` |
| 修改 | `app/src/main/cpp/CMakeLists.txt`、`AndroidManifest.xml`、`MainActivity.kt`、`AppNavHost.kt`、`ClankerSettingsScreen.kt`、`proguard-rules.pro`、`res/values{,-zh-rCN}/strings.xml`、`.github/workflows/build.yml`、`.gitignore`、`README.md`、`CHANGELOG.md` |

### 兼容性与取舍

- **不启用 `ffi-dataplane`**：应用通过 Android TUN 传输 IP 包，不需要 EasyTier 的用户态 socket 接口，可显著减小 APK 体积。
- **只路由虚拟子网**：EasyTier 的公网连接必须走物理网络，而 FFI 没有 `protect()` 钩子；接管默认路由会断开节点连接，也会影响设备上的其他应用。
- **DHCP 与固定 IP 互斥**：开启 DHCP 后 TOML 不写 `ipv4`，从源头避免配置冲突；地址仍从运行状态读取，建隧逻辑无需分支。
- **加密保持默认开启**：不提供关闭入口，避免用户误配导致流量明文。
- **`bind_device` 在 Android 上为 advisory**：EasyTier 核心在 Android 构建上关闭了接口绑定，保留该开关仅为与上游行为一致。

### 验证

```bash
# 1. 构建 FFI 并确认产物
ANDROID_NDK_ROOT=/path/to/android-ndk-29.0.13113456 ./scripts/build-easytier.sh
ls -l app/src/main/jniLibs/*/libeasytier_ffi.so

# 2. 打包并确认 .so 进入 APK
./gradlew assembleRelease
unzip -l app/build/outputs/apk/release/*.apk | grep easytier

# 3. 单元测试（TOML 生成、DHCP、转义、子网计算、状态解析）
./gradlew :app:testDebugUnitTest --tests net.rpcsx.EasyTierConfigTest
```

---

## 建议在 easytier-ffi-kit 中的落位

仓库当前按 `src/`、`reference/`、`setup/`、`tests/`、`docs/`、`patches/` 组织，建议：

```
patches/0044-rpcsx-android-easytier.patch   # 对 rpcsx-ui-android 的完整补丁
reference/rpcsx-android/                    # 可复用的集成代码
  easytier_jni.cpp                          #   JNI 桥（dlopen + dlsym）
  EasyTierConfig.kt                         #   表单 -> TOML
  EasyTierController.kt                     #   启动/停止/状态轮询
  EasyTierVpnService.kt                     #   VpnService + TUN 交接
  EasyTierNative.kt                         #   JNI 声明
docs/rpcsx-android.md                       # 架构、构建、排错（docs/EASYTIER.md）
setup/build-easytier-ffi-android.sh         # scripts/build-easytier.sh
```

其中 `patches/0044-rpcsx-android-easytier.patch` 可由现有交付物
`download/rpcsx-ui-android-easytier.patch` 改名得到（`patch -p1` 可干净应用）。
