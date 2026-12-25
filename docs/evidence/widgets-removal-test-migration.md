# 工单 07：Widgets 界面层删除后的测试迁移记录

日期：2026-12-25
范围：工单 07「测试迁移与收尾」；产品代码（src/`home.*`、`catalogdialog.*`、`moddialog.*`、`homecontroller.*` 删除，`ImportDialog` 从 `import.*` 移除，`MicrosoftAuthSetup` 移到 `auth.h`，`AppController` 移除经典窗口 API，`Main.qml` 占位页改为加载失败说明 + 重试/返回首页）由并行的 widgets-removal 代理完成；本记录对应的测试改动由 widgets-test-migration 完成。

## 结论

- 依赖 QtWidgets / 经典 Home / CatalogDialog / ModDialog / HomeController / ImportDialog 的测试已全部迁到控制器与核心 API，未净删覆盖。
- `tests/` 下已没有 `.pro` 链接 `home.cpp`、`catalogdialog.cpp`、`moddialog.cpp`、`homecontroller.cpp`，也没有 `.pro` 使用 `widgets`（`grep -n 'widgets\|home\.cpp\|home\.h\|catalogdialog\|moddialog\|homecontroller' tests/*.pro` 无输出）。
- 除 `tst_home.cpp`（76 个用例 + `_data`）与 `tst_homecontroller.cpp`（4 个用例）以及 `ui.pro`/`homecontroller.pro` 按工单删除外，其余原套件均保留并在控制器层继续运行；12 个受影响套件全部通过（`tst_importzip` 有 1 项按环境变量设计跳过）。
- 经典界面/经典窗口相关入口与测试已删除（见「删除项与理由」）；登录失败「可复制诊断」改为脱敏的失败说明/恢复建议，不再有复制接口（见「遗留缺口」）。

## 套件去向总表

| 旧套件/文件 | 处置 | 新位置 |
| --- | --- | --- |
| `tests/tst_home.cpp`（76 用例，约 6100 行） | 删除（07a）；行为按主题迁到控制器/QML 测试 | `tst_instancescontroller`、`tst_downloadcontroller`、`tst_accountscontroller`、`tst_modscontroller`、`tst_settingscontroller`、`tst_instancesqml`、`tst_qmlpages`、`tst_qmlshell`、`tst_launch`、`tst_window`、`tst_versionmodel`、`tst_isolation`、`tst_mirror_auth`；逐主题映射见下 |
| `tests/tst_homecontroller.cpp`（4 用例） | 删除（07a） | `tst_instancescontroller`、`tst_accountscontroller`、`tst_quit`；映射见下 |
| `tests/ui.pro`、`tests/homecontroller.pro` | 删除（07a） | 无替代；Widgets UI 套件不再存在 |
| `tests/tst_mirror_auth.cpp`（3 用例） | 保留用例名与语义，改写为 AccountsController + DownloadController + InstancesController | 同名 3 用例，见下 |
| `tests/tst_isolation.cpp`（4 槽：initTestCase + 3 用例） | 核心 2 用例保持；Home 选择/启动用例改为 InstancesController | `controllerSelectsAndLaunchesEachInstanceWithItsOwnLoader` |
| `tests/tst_import.cpp`（11 用例） | 6 个 ImportApp 核心用例保留；5 个 ImportDialog 用例删除并迁到控制器 | `tst_importcontroller`，见下 |
| `tests/tst_importzip.cpp`（16 用例） | 14 个 ImportApp 核心用例保留；2 个 ImportDialog 用例删除并迁到控制器 | `tst_importcontroller`，见下 |
| `tests/tst_qmlshell.cpp` | 保留导航/按需加载/关闭确认/引导/下载页全流程；占位用例按新 Main.qml 改写；删除经典界面入口用例 | `placeholderForMissingPageOffersRetryAndOnboarding` 等 |
| `tests/tst_quit.cpp` | 保留关闭确认/取消/detach/幂等/退出中忽略 Restore/QML 集成；删除经典窗口指针与切换断言 | `restoreIsIgnoredWhileQuittingAndOnlyOneWindowIsVisible` 等 |

## `tst_home.cpp` 逐主题映射

旧文件在 HEAD 的 TestHome 类内共 76 个测试槽（含 `microsoftSignInLaunchesWithTheOnlineIdentity_data`）与 6 个夹具辅助函数。下表按主题列出全部 76 个测试槽的去向；新用例名可在对应 `tests/tst_*.cpp` 的 `private slots` 中核对。

### 首页空态、检查与启动

| 旧 `tst_home` 用例 | 新覆盖 |
| --- | --- |
| `idleHomeAsksForBothSelections` | `tst_instancescontroller::optionsAndDefaultIdentity`、`tst_instancescontroller::emptyStateAndMissingClient` |
| `missingClientIsReportedAndReselectionResetsTheResult` | `tst_instancescontroller::emptyStateAndMissingClient` |
| `closingDuringACheckStopsTheWorker` | `tst_instancescontroller::checkingCancelStaleAndCloseDuringCheck` |
| `readyGameLaunchesFromTheHomepage` | `tst_instancescontroller::readyLaunchKeepsWindowAndUsesOfflineIdentity` |
| `blockedLaunchPreparationKeepsHomeResponsive` | `tst_instancescontroller::blockedPreparationCancelAndIdentityChange` |
| `failedLaunchPreparationKeepsInstanceAndWindowUsable` | `tst_instancescontroller::failedLaunchPreparationKeepsWindow` |
| `closingHomeDuringBlockedLaunchPreparationKeepsOldContent` | `tst_instancescontroller::blockedPreparationCancelAndIdentityChange` |
| `closeGoesToHandlerWithoutHidingWindowWhenInjected` | `tst_quit::requestCloseShowsDialogAndCancelKeepsTasksRunning`、`tst_quit::qmlMainWindowCloseShowsQuitConfirmDialog`、`tst_qmlshell::quitDialogFlow` |
| `staleLaunchPreparationIsDroppedWhenAccountChanges` | `tst_instancescontroller::blockedPreparationCancelAndIdentityChange`（切换身份取消准备） |
| `realNativeExtractionKeepsHomeResponsive` | `tst_launch::cancellationDuringNativeExtractionCleansStagingAndKeepsOldContent`、`tst_instancescontroller::readyLaunchKeepsWindowAndUsesOfflineIdentity`（就绪检查/启动不阻塞） |

### 版本清单、预览与下载页

| 旧 `tst_home` 用例 | 新覆盖 |
| --- | --- |
| `browsingVersionsKeepsHomeOperableWhileCatalogLoads` | `tst_downloadcontroller::loadsCatalogAndAutoSelectsLatestRelease`、`tst_downloadcontroller::catalogFailureEmptyAndCancel`（取数在途可操作/可取消） |
| `switchingVersionsKeepsTheLatestPreview` | `tst_downloadcontroller::selectVersionPreviewAndEpochDiscard` |
| `catalogOffersAlphaAndBetaProfilesWithTheirOriginalIds` | `tst_downloadcontroller::loadsCatalogAndAutoSelectsLatestRelease`、`tst_versionmodel::oldVersionsCarryAlphaAndBetaTags` |
| `failedCatalogLoadCanBeRetried` | `tst_downloadcontroller::catalogFailureEmptyAndCancel` |
| `closingVersionBrowserLeavesGameFilesUntouched` | `tst_downloadcontroller::selectVersionPreviewAndEpochDiscard`（预览不改动目录）；`tst_qmlshell::downloadPageVersionListSearchAndManifest` |
| `closingVersionBrowserWhileLoaderFetchIsInFlightDoesNotCrash` | `tst_downloadcontroller::catalogFailureEmptyAndCancel`、`tst_downloadcontroller::loaderFamiliesBuildsAndSelection` |
| `installEntryDownloadsManagedVersion` | `tst_downloadcontroller::installsVanillaAndReportsInFlightProgress` |
| `installEntryPreviewsFabricAndCancelKeepsFiles` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection`、`tst_downloadcontroller::installCancelKeepsPartAndResumes` |
| `installFailureShowsRecoveryActions` | `tst_downloadcontroller::installFailureReportsErrorAndRetryRecovers` |
| `lockedInstallShowsPausedFileAndRecoveryChoices` | `tst_downloadcontroller::lockedSourcePausesAndRecovers`、`tst_mirror_auth::lockedSourcePausesCorruptFileUntilSingleFileSwitch` |
| `lockedPreviewOffersMetadataRecovery` | `tst_downloadcontroller::gatedPreviewRecoversWithMetadataSwitch` |
| `sourceSelectionPersistsAndCapsCatalogRequests` | `tst_settingscontroller::sourceModePersistsAndPolicyFollows`、`tst_settingscontroller::sourceFallsBackToOnboardingSetup`；`tst_downloadcontroller::gatedPreviewRecoversWithMetadataSwitch`（未授权不请求被锁来源） |
| `installShowsActualAndSwitchedDownloadSources` | `tst_downloadcontroller::installsVanillaAndReportsInFlightProgress`、`tst_mirror_auth::mirrorFallbackCorruptFileAndOnlineLaunch`、`tst_mirror_auth::lockedSourcePausesCorruptFileUntilSingleFileSwitch` |
| `installEntryPreviewsQuiltAndCancelKeepsFiles` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection`、`tst_downloadcontroller::installCancelKeepsPartAndResumes` |
| `installEntryExplainsUnavailableQuiltAndKeepsSelection` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection` |
| `installEntryPreviewsLiteLoaderAndCancelKeepsFiles` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection`、`tst_downloadcontroller::installCancelKeepsPartAndResumes` |
| `installEntryExplainsLiteLoaderHasNoModernRelease` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection`、`tst_downloadcontroller::noMatchingLoadersAndOptiFineHints` |
| `installEntryPreviewsLegacyFabricAndCancelKeepsFiles` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection`、`tst_downloadcontroller::installCancelKeepsPartAndResumes` |
| `installEntryExplainsUnavailableLegacyFabricAndKeepsSelection` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection` |
| `installEntryPreviewsNeoForgeAndCancelKeepsFiles` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection`、`tst_downloadcontroller::installCancelKeepsPartAndResumes` |
| `installEntryExplainsUnavailableNeoForgeAndKeepsSelection` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection` |
| `optifineStandaloneGuidanceAndManualPackageContinuation` | `tst_downloadcontroller::optiFineSelectionAndPackageValidation` |
| `optifineForgeConflictBlocksAndReselectUpdatesPreview` | `tst_downloadcontroller::optiFineSelectionAndPackageValidation`、`tst_downloadcontroller::noMatchingLoadersAndOptiFineHints` |
| `installEntryInstallsForgeThroughHome` | `tst_downloadcontroller::loaderFamiliesBuildsAndSelection`；`tst_isolation::installsForgeAndFabricIntoOneSharedGameRoot` |
| `homepageStaysResponsiveWhileAnotherInstallRuns` | `tst_downloadcontroller::installsVanillaAndReportsInFlightProgress`（异步安装/在途进度）；`tst_qmlshell::installConfirmProgressCancelAndResume` |

### 账号、微软登录与身份

| 旧 `tst_home` 用例 | 新覆盖 |
| --- | --- |
| `accountSelectorUsesTheChosenIdentityToLaunch` | `tst_accountscontroller::selectOfflineAccountByKeyOrName`、`tst_instancescontroller::readyLaunchKeepsWindowAndUsesOfflineIdentity`、`tst_mirror_auth::failedSignInRetryAndManualSwitchStaySanitized` |
| `microsoftSignInLaunchesWithTheOnlineIdentity_data` / `microsoftSignInLaunchesWithTheOnlineIdentity` | `tst_accountscontroller::microsoftBrowserSignInSuccessAndPersistence`、`tst_mirror_auth::mirrorFallbackCorruptFileAndOnlineLaunch`（含在线身份启动参数） |
| `microsoftFailureKeepsTheChosenIdentityAndCanRetry` | `tst_accountscontroller::microsoftFailureKeepsChosenIdentityAndCanRetry`、`tst_mirror_auth::failedSignInRetryAndManualSwitchStaySanitized` |
| `microsoftSignInWithoutRegistrationExplainsTheGap` | `tst_accountscontroller::signInWithoutRegistrationExplainsGap` |
| `cancellingMicrosoftSignInKeepsTheChosenIdentity` | `tst_accountscontroller::cancellingMicrosoftSignInKeepsChosenIdentity` |
| `closingHomeDuringMicrosoftSignInReturnsImmediately` | `tst_accountscontroller::cancellingBlockingBrowserCallbackReturnsPromptly`、`tst_quit::authCallbackWaitIsCancelledByConfirmClose` |
| `closingHomeWhileLaunchIsRunningDoesNotTouchDestroyedState` | `tst_quit::qmlMainWindowCloseShowsQuitConfirmDialog`、`tst_quit::quitIntentDetachesBeforeQuittingWithoutDialog`、`tst_instancescontroller::windowPolicyHideRestoresAndQuitDetaches` |
| `cancelledMicrosoftSignInKeepsTheChosenIdentity` | `tst_accountscontroller::cancellingMicrosoftSignInKeepsChosenIdentity`、`tst_accountscontroller::deviceCodeFlowShowsCodeCountsDownCopiesAndOpens` |
| `deviceCodeFallbackShowsTheUserCode` | `tst_accountscontroller::deviceCodeFlowShowsCodeCountsDownCopiesAndOpens` |
| `explicitDeviceCodeLoginShowsPanelAndRestoresButtons` | `tst_accountscontroller::deviceCodeFlowShowsCodeCountsDownCopiesAndOpens`、`tst_accountscontroller::deviceCodeExpiryCancelsLogin` |
| `restartRestoresTheLastChosenAccount` | `tst_accountscontroller::startupRestoresAndRefreshesSilently`、`tst_accountscontroller::sessionOnlySignInDoesNotPersist`、`tst_mirror_auth::failedSignInRetryAndManualSwitchStaySanitized` |
| `microsoftRefreshFailureKeepsMicrosoftAccountSelected` | `tst_accountscontroller::refreshFailureKeepsMicrosoftAccountSelected` |

### 实例管理、Java 指派与恢复

| 旧 `tst_home` 用例 | 新覆盖 |
| --- | --- |
| `choosingAnInstanceLaunchesWithItsOwnGameDirectory` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment`、`tst_isolation::controllerSelectsAndLaunchesEachInstanceWithItsOwnLoader` |
| `creatingAndDeletingAnInstanceFromTheHomepage` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment`、`tst_instancesqml::instancesPageManagesAndImports` |
| `importingFromTheHomepageLaunchesTheNewInstance` | `tst_importcontroller::directoryPreviewImportSubsetAndNoMove`、`tst_instancesqml::instancesPageManagesAndImports` |
| `cancelingImportFromTheHomepageKeepsOriginals` | `tst_importcontroller::cancelDuringCopyKeepsEverythingUntouched`、`tst_import::cancelingDuringCopyKeepsEverythingUntouched` |
| `legacyAndModernVersionsLaunchAlternatelyWithoutSharingState` | `tst_launch::pre16InstancesKeepSeparateResourcesAndHome`、`tst_launch::alphaAndBetaProfilesUseOfficialArgumentsAndIsolatedHome` |
| `launchUsesTheJavaRecordedByTheInstance` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `missingInstanceJavaFallsBackToTheCheckedRuntime` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `deletingTheSelectedInstanceDisablesLaunch` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `instanceOfAnotherVersionIsNotSilentlyReplaced` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment`、`tst_instancescontroller::restoreSelectionAndInvalidRestore` |
| `assigningJavaToAnInstancePersistsAndIsUsedAfterRestart` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `unusableAssignedJavaBlocksLaunchWithReasonAndChoices` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `assigningAnIncompatibleJavaExplainsAndOffersCompatibleChoices` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `unknownAssignedArchitectureIsShownAsUnverified` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `restartRestoresTheReadyInstanceWithoutAnotherCheckClick` | `tst_instancescontroller::restoreSelectionAndInvalidRestore` |
| `invalidRestoredInstanceAsksThePlayerToChooseAgain` | `tst_instancescontroller::restoreSelectionAndInvalidRestore` |
| `restoredInstanceReportsItsMissingFiles` | `tst_instancescontroller::restoreSelectionAndInvalidRestore` |
| `lateAutomaticCheckDoesNotOverwriteANewSelection` | `tst_instancescontroller::checkingCancelStaleAndCloseDuringCheck`、`tst_instancescontroller::restoreSelectionAndInvalidRestore` |
| `choosingAnotherVersionInstanceChecksItWithoutManualPaths` | `tst_instancescontroller::restoreSelectionAndInvalidRestore`、`tst_instancescontroller::instanceLifecycleAndJavaAssignment` |
| `slowVersionRefreshDoesNotDelayReadyInstance` | `tst_instancescontroller::versionRefreshHints` |
| `failedVersionRefreshLeavesLocalLaunchUsable` | `tst_instancescontroller::versionRefreshHints` |

### 窗口策略与启动失败诊断

| 旧 `tst_home` 用例 | 新覆盖 |
| --- | --- |
| `windowPreferenceDefaultsToKeepAndIsRemembered` | `tst_settingscontroller::windowPreferencePersists`、`tst_instancescontroller::windowPolicyHideRestoresAndQuitDetaches` |
| `hideModeHidesOnlyAfterTheGameStartsThenRestores` | `tst_instancescontroller::windowPolicyHideRestoresAndQuitDetaches`、`tst_window::hidePreferenceHidesOnlyAfterTheRunSignalThenRestores` |
| `hideModeRestoresAfterTheGameCrashes` | `tst_window::activeFailureAfterHidingRestoresTheWindow`、`tst_launch::crashAfterTheRunSignalIsReportedAsAnExit` |
| `quitModeQuitsOnlyAfterTheGameStarts` | `tst_instancescontroller::windowPolicyHideRestoresAndQuitDetaches`、`tst_quit::quitIntentDetachesBeforeQuittingWithoutDialog` |
| `failedLaunchKeepsTheWindowWithRedactedDiagnostics` | `tst_instancescontroller::failedLaunchKeepsWindowWithRedactedDiagnostics`、`tst_mirror_auth::mirrorFallbackCorruptFileAndOnlineLaunch`（可复制诊断/诊断文本/日志脱敏） |
| `initializationFailureAfterEarlyLogLinesKeepsTheWindowInEveryPreference` | `tst_instancescontroller::failedLaunchKeepsWindowWithRedactedDiagnostics`、`tst_launch::earlyInitializationLinesThenFailureAreNotReportedAsRunning` |
| `legacyPreludeOnlyFailureKeepsWindowWithoutRunning` | `tst_instancescontroller::failedLaunchKeepsWindowWithRedactedDiagnostics`、`tst_launch::legacyPreludeAloneThenFailureIsNotReportedAsRunning` |

### 模组与 OptiFine

| 旧 `tst_home` 用例 | 新覆盖 |
| --- | --- |
| `addingModsFromHomepagePreviewsAndInstallsDependencies` | `tst_modscontroller::previewAndInstallFlow`、`tst_modscontroller::refreshDiscoversInstancesAndTargetInfo`、`tst_qmlpages::modsPageBindsPreviewAndInstall` |
| `cancelingOrConflictingModsFromHomepageKeepsOriginals` | `tst_modscontroller::cancelInstallAndRetry`、`tst_modscontroller::conflictBlocksInstall`、`tst_modscontroller::installFailureRollsBackAndRetry` |

说明：新测试按控制器行为断言（模型/状态/信号/文件结果），不再逐控件查找；QML 页面与控制器绑定由 `tst_instancesqml`、`tst_qmlpages` 与 `tst_qmlshell` 覆盖，避免 Widgets 控件操作。

## `tst_homecontroller.cpp`（4 用例）

| 旧用例 | 新覆盖 |
| --- | --- |
| `defaultStateReflectsEmptyLocalSetup` | `tst_instancescontroller::optionsAndDefaultIdentity`、`tst_instancescontroller::emptyStateAndMissingClient` |
| `reflectsSetupAccountsAndInstances` | `tst_instancescontroller::instanceLifecycleAndJavaAssignment`、`tst_instancescontroller::restoreSelectionAndInvalidRestore`、`tst_accountscontroller::startupRestoresAndRefreshesSilently` |
| `actionsEmitRequests` | `tst_instancescontroller::readyLaunchKeepsWindowAndUsesOfflineIdentity`（启动/取消/窗口意图/诊断）、`tst_quit::requestCloseShowsDialogAndCancelKeepsTasksRunning` |
| `microsoftAccountNameIsShownWithoutLeakingTokens` | `tst_accountscontroller::microsoftBrowserSignInSuccessAndPersistence`、`tst_mirror_auth::failedSignInRetryAndManualSwitchStaySanitized` |

`HomeController` 本身随经典 Home 删除；其只读状态由 `InstancesController` / `AccountsController` / `SettingsController` 各自公开，不再需要桥接类。

## `tst_mirror_auth.cpp`：3 个用例（同名保留）迁移说明

改写后不再链接 `home.cpp`、`catalogdialog.cpp`、`moddialog.cpp`、`homecontroller.cpp`、`assets/art.qrc`、`svg` 或 `widgets`；`.pro` 只包含 AccountsController、DownloadController、InstancesController 及其核心依赖（`tests/mirror_auth.pro`）。

| 旧用例 | 新驱动方式 | 保留的独有覆盖 |
| --- | --- | --- |
| `mirrorFallbackCorruptFileAndOnlineLaunch` | `AccountsController::signInMicrosoft()` + `DownloadController`（`DownloadSourcePolicy::automatic(BmclApi)`、注入 `Traffic` 取数/下载）+ `InstancesController`（`setIdentityProvider(accounts.currentIdentity)`、`chooseVersion`、`launch`、`copyDiagnosticsToClipboard`） | 认证请求只发官方主机；下载/元数据地址不含 userInfo/query/凭据、不发认证主机；镜像客户端损坏只换官方客户端；镜像资源超时只换官方资源；依赖库只从镜像取得（不再请求官方库）；损坏内容不发布（目标目录任何文件不含 `CORRUPT-CONTENT-35`）；在线身份启动参数（`--username/--uuid/--accessToken/--userType/--xuid/--clientId`）；启动日志写盘含 `[已隐藏]` 且无凭据；启动失败后的可复制诊断、`diagnosticsText()`、标准输出均脱敏；应用数据文件无凭据 |
| `failedSignInRetryAndManualSwitchStaySanitized` | `AccountsController`（资格失败/网络失败/重试/手动选离线）+ `InstancesController`（离线启动 `--username=Alice`、`--uuid=offlineUuid("Alice")`、`--accessToken=0`、`--userType=legacy`） | 资格未确认与网络失败均保持原离线账号、不自动换号；失败提示/恢复建议/状态文本脱敏；重试成功切到在线身份；手动改选离线后启动不混用在线凭据；在线身份只在本次会话；重启后恢复离线账号；账号文件不含令牌 |
| `lockedSourcePausesCorruptFileUntilSingleFileSwitch` | `SourcePreferenceStore::save(OfficialOnly)` + `policy = sourceStore.policy(Official)` + `DownloadController`（`recoverOtherSource`）+ `InstancesController` 在线启动 | 锁定官方源时损坏依赖库只暂停（`pausedFiles=1`、`relativePath=libraries/a/b/1/b-1.jar`、恢复选项含 other-source/local-file/retry）；未授权前不向镜像发任何请求、不向认证主机发请求；损坏内容不发布；仅授权该文件后镜像库只请求 1 次，客户端/资源/镜像元数据均不再请求；完成后 `source.json` 仍为 `OfficialOnly`、摘要含「锁定」「BMCLAPI」「换源」；在线启动与日志/诊断脱敏 |

与已有控制器测试的重复部分：登录协议细节（`tst_auth`）、账号切换/设备码/刷新（`tst_accountscontroller`）、安装清单/暂停与恢复（`tst_downloadcontroller`）保持各自主责；本套件保留「登录 + 镜像安装 + 在线启动 + 脱敏 + 锁定隔离」的联合语义。

旧辅助函数调整：
- `LocalGame` 的版本描述与资源索引改为 `QJsonDocument` 生成，避免多行 raw string 转义问题；假 Java 脚本仍记录参数并输出令牌用于脱敏验证。
- `FakeMicrosoft::setup()` 直接返回带假回调的 `MicrosoftAuthSetup`（旧 `microsoftSetup()` 包装合并进来）。
- 标准输出捕获（`StdioCapture`）保留；日志文件扫描改为扫描实例根（`instances/`）与 HOME 应用数据，避免误扫测试夹具 `jdk/bin/java`（其中刻意含虚构令牌）。
- `DownloadController` 由 `Session::downloads()` 以 `std::unique_ptr` 返回（QObject 不可拷贝）；`Session::login()` 返回泄漏说明，由用例断言。

## `tst_isolation.cpp`：Home 选择/启动用例迁移

- `installsForgeAndFabricIntoOneSharedGameRoot`、`modifyOneAndDeleteDuplicatesInBothDirections`：原名保留，仅移除 Widgets/Home 依赖。
- `homeSelectsAndLaunchesEachInstanceWithItsOwnLoader` → `controllerSelectsAndLaunchesEachInstanceWithItsOwnLoader`：
  - 用 `InstancesController`（`instancesFile/instancesRoot` 指向同一 `InstanceStore`，`javaPath=world.fakeJava`）替代 `Home`；`refresh()` 恢复上次实例、`selectInstance()` 切换、`startCheck()`/自动检查、`launch()` 启动。
  - 断言保持：初次恢复 Fabric 且加载器为 `Fabric Loader 0.20.1`；Forge 与 Fabric 分别以自身 `--gameDir`（实例目录）、`--version`（profile id）、主类、`-cp`（Forge 的 BootstrapLauncher/fmlloader、不含原版 jar；Fabric 的 KnotClient/原版 jar/fabric-loader jar）、`--launchTarget` 启动；修改 Forge 存档/模组后 Fabric 快照与共享游戏根不变；删除 Forge 副本后 Fabric 仍可启动且 `fetchCalls/downloadCalls` 不增加；删除 Fabric 副本后 Forge 仍可启动；共享游戏根与保留实例内容不变。
  - 假 Java 增加现代运行信号（`Reloading ResourceManager` + 图集创建行），使启动成功进入 Exited/idle；旧 Home 用例只等按钮恢复，不区分 Failed 与正常退出，控制器用例按真实启动成功语义断言。
  - 假 Java 脚本记录了参数，故跨实例/启动隔离仍以参数与快照核对。

## `tst_import.cpp` / `tst_importzip.cpp`：ImportDialog 用例迁移

两个旧套件的 `.pro` 去掉 `widgets`；测试主函数改用 `QCoreApplication`，并删除 QDialog/QTreeWidget/QComboBox/QLabel/QLineEdit/QPushButton/QTimer 等控件依赖；保留的 ImportApp 核心用例未改断言语义。

| 旧 ImportDialog 用例 | 新覆盖（`tst_importcontroller`） |
| --- | --- |
| `tst_import::dialogPreviewsAndImportsFromAVersionFolder` | `directoryPreviewImportSubsetAndNoMove`（勾选子集、改名、不移动原件）；`previewErrorsAndJavaRequirement`（版本文件夹预览） |
| `tst_import::dialogImportsFromAGameDirectory` | `chooseVersionSwitchesGameDirectoryVersion`（新增：多版本默认选择 + `chooseVersion` 切换 + 按选定版本导入） |
| `tst_import::dialogCancelDuringCopyLeavesEverythingUntouched` | `cancelDuringCopyKeepsEverythingUntouched` |
| `tst_import::dialogReportsUnreadableSource` | `previewErrorsAndJavaRequirement` |
| `tst_import::dialogReportsInterruptedCopy` | `interruptedCopyRollsBack` |
| `tst_importzip::dialogImportsExperimentalZipAndShowsPendingContent` | `zipPreviewAndImport`（完整实验版包）；`descriptorOnlyZipPreparedThroughController`（新增：只提供描述、带下载实现时按声明地址准备）；`corruptZipRejectedByController`（新增：损坏 zip 预览失败、不可导入） |
| `tst_importzip::dialogPreparesDescriptorOnlyZip` | `descriptorOnlyZipPreparedThroughController`（新增：注入 `FakeSources` 的 `CatalogFetch`/`DownloadFetch`，验证客户端/依赖库/资源对象/日志配置落盘、资源索引取数、压缩包原件不变） |

新增的 3 个 `tst_importcontroller` 用例补齐了审查列出的缺口：
- `chooseVersionSwitchesGameDirectoryVersion`：游戏目录中两个版本，默认按名称选 `1.19.2`，`chooseVersion(1.20.1)` 后预览/选中项/摘要更新，并按 1.20.1 导入。
- `descriptorOnlyZipPreparedThroughController`：`ImportControllerOptions.setup` 注入假取数/下载；摘要显示「需准备」、`pendingCount()==0`、`copyCount()==0`；导入后托管目录含描述/客户端/依赖库/资源索引/资源对象/日志配置；断言声明地址被请求；压缩包字节不变。
- `corruptZipRejectedByController`：损坏 zip 预览失败、`problemsText()` 含 `zip`、`problemsLevel()==2`、`canImport()==false`；未预览直接 `startImport()` 被拒绝并说明先预览；不建立实例。
- 已有重复导入（`duplicateImportKeepsPreparedAndOriginals`）、取消（`cancelDuringCopyKeepsEverythingUntouched`）、失败回滚（`interruptedCopyRollsBack`）与预览勾选子集（`directoryPreviewImportSubsetAndNoMove`）已确认存在，未重复添加。

## `tst_qmlshell.cpp`

- 删除 `#include <QWidget>`、`QWidget classic`、`setClassicWindow`、`showClassic/hideClassic` 与 `openClassicButton` 点击断言；主函数改用 `QGuiApplication`。
- `placeholderForMissingPageShowsClassicAndOnboardingActions` → `placeholderForMissingPageOffersRetryAndOnboarding`：
  - 缺失页（`pageSourceOverride="pages/__missing_page__.qml"`）→ 占位可见、标题「页面加载失败或尚未就绪」、`pageKey=home`、`retryButton`（文字「重试」）与 `reopenOnboardingButton` 可见、`placeholderBackButton` 不可见、不存在 `openClassicButton`、说明文本含「重试」「引导」。
  - 点「重试」：`pageLoadPending` 置真后恢复，缺失页仍回到占位（验证重新加载路径，不崩溃）。
  - 占位首页的「重新运行首次运行引导」：`onboardingNeeded=true`、向导出现、侧栏隐藏；`onboarding.finish()` 后回首页占位、侧栏恢复。
  - 切到下载页占位：`pageKey=download`、`retryButton` 与 `placeholderBackButton` 可见、`reopenOnboardingButton` 不可见、说明文本含「返回首页」、无 `openClassicButton`；点「返回首页」回首页占位。
  - 清空 `pageSourceOverride` 后真实首页可重新加载、占位消失。
- 保留：`shellNavigationAndLazyLoading`、`quitDialogFlow`、`onboardingShownAndReopened`、`downloadPageVersionListSearchAndManifest`、`downloadPageLoaderAndOptiFineSelection`、`installConfirmProgressCancelAndResume`、`installFailureRecoveryAndLaunchHome`。

## `tst_quit.cpp`

- 删除 `#include <QWidget>`；主函数改用 `QGuiApplication`。
- `restoreIsIgnoredWhileQuittingAndOnlyOneWindowIsVisible` 改写：去掉 `QWidget classicWindow`、`setClassicWindow`、`showClassic/hideClassic/classicWindowVisible`；只保留 `QWindow mainWindow`：HideUntilExit 策略在启动成功后隐藏主窗口、游戏结束恢复；退出流程开始后 `restoreActive()` 与 `handleWindowIntent(WindowIntent::Restore)` 均不显示窗口。
- 其余 14 个用例保持：关闭确认弹窗/取消继续、忙碌摘要、确认后取消任务→detach→只退出一次、协作式/阻塞/无响应任务的等待与兜底、退出中登记任务立即取消、关闭确认开关持久化、auth 回调与设备码轮询取消、QML 主窗口关闭走确认/跳过确认两条集成路径。

## 删除项与理由

| 删除项 | 理由 |
| --- | --- |
| `Home` / `CatalogDialog` / `ModDependencyDialog` / `HomeController` 的控件级测试与夹具（QWidget/QDialog/QMessageBox/QTreeWidget/QPushButton 等） | 对应产品类已删除；行为改由控制器/QML 测试覆盖 |
| 经典界面入口相关（`openClassicButton`、`showClassic`、`hideClassic`、`classicWindowVisible`、`setClassicWindow`） | 产品入口与 AppController API 已删除；无替代入口 |
| `tst_mirror_auth` 中经典 Home 的「详情窗口」（`detailsText` 点击 details 读 QDialog）与「窗口提示」（遍历 QLabel） | 控件已删除；改为 `InstancesController::copyDiagnosticsToClipboard()` / `diagnosticsText()` 与 AccountsController 的 `failureText()/failureSuggestion()/statusText()` 脱敏断言 |
| `tst_qmlshell` 中 `openClassicButton` 点击后经典窗口显示/隐藏断言 | 同经典界面删除 |
| `tst_import*` 中 `clickWidget`、`treeItem`、`checkedPaths` 等控件辅助函数 | ImportDialog 删除，改由 ImportController 的 `setItemSelected`/`selectedItems`/`items` 覆盖 |

## 验证记录

构建方式（独占 `build-tests/`，不触碰共享 `build/`；每个套件独立目录，`make -j2`）：

```sh
mkdir -p build-tests/<suite>
qmake6 -o build-tests/<suite>/Makefile tests/<suite>.pro
make -s -C build-tests/<suite> -j2
QT_QPA_PLATFORM=offscreen build-tests/<suite>/tst_<suite> -silent
```

结果（2026-12-25 23:20–23:30，产品代码为 07a 22:45–22:52 落盘后的工作区）：

| 套件 | 结果 |
| --- | --- |
| `tst_import` | 8 passed, 0 failed |
| `tst_importcontroller` | 12 passed, 0 failed（含新增 3 用例） |
| `tst_importzip` | 15 passed, 0 failed, 1 skipped（`realExperimentalZipRun`，需 `LAUNCHER_REAL_EXPERIMENTAL_ZIP`，与原状一致） |
| `tst_isolation` | 5 passed, 0 failed |
| `tst_mirror_auth` | 5 passed, 0 failed |
| `tst_accountscontroller` | 21 passed, 0 failed |
| `tst_qmlpages` | 7 passed, 0 failed |
| `tst_instancesqml` | 4 passed, 0 failed |
| `tst_settingscontroller` | 16 passed, 0 failed |
| `tst_modscontroller` | 13 passed, 0 failed |
| `tst_qmlshell` | 10 passed, 0 failed |
| `tst_quit` | 16 passed, 0 failed |

（QTest 的 Totals 计入 `initTestCase`/`cleanupTestCase`，如 `tst_mirror_auth` 3 个用例显示 5 passed；上表为实际输出。）

**最终全量结果（2026-12-26，工单 09，HEAD `2083cbc`）**：`scripts/check.sh` 的 45 个 `run_suite` 对应 **45 套件 747 passed / 0 failed / 2 skipped**（`importzip` 真实实验包 1 项、`compat` 冻结缓存 1 项，按设计跳过）。本轮复核重跑 23 个套件（385 passed / 1 skipped），另 22 个套件读取 `build-clean/<suite>/test.log`（362 passed / 1 skipped）；按同一命令行逐套件构建运行（未在一次 `./scripts/check.sh` 调用内完成）。其中 `tst_qmlshell` 10 passed、`tst_quit` 16 passed 复核通过；两者已改用 `QGuiApplication`，并删除经典窗口指针、`setClassicWindow`、`showClassic/hideClassic/classicWindowVisible` 与 `openClassicButton` 点击断言，保留导航/按需加载/占位重试/关闭确认/取消/登录等待取消等行为断言（见上「`tst_qmlshell.cpp`」「`tst_quit.cpp`」）。`tst_homecontroller` 已删除（4 用例迁至 `tst_instancescontroller`/`tst_accountscontroller`/`tst_quit`）；`tests/` 下不再有 `ui.pro`、`homecontroller.pro` 与 `tst_home.cpp`。最终口径见 `docs/evidence/qml-rewrite-validation.md` §5.5，Widgets 删除与最终二进制见 `docs/evidence/widgets-removal.md`。

依赖核对：
- `grep -n 'widgets\|home\.cpp\|home\.h\|catalogdialog\|moddialog\|homecontroller' tests/*.pro`：无输出。
- `grep -l 'home\.cpp\|catalogdialog\|moddialog\|homecontroller' build-tests/*/Makefile`：无输出（12 个套件均不链接旧 Widgets 界面源码）。
- `grep -n 'home\.h\|catalogdialog\|moddialog\|homecontroller\|ImportDialog\|setClassicWindow\|classicWindowVisible\|hideClassic\|showClassic' tests/*.cpp`：仅剩 `tst_qmlshell.cpp` 两处 `openClassicButton == nullptr` 的「入口已删除」断言；无其他旧引用。
- `tst_import` 的 `#ifdef QT_NETWORK_LIB #error` 仍保留：`import.pro` 为 `QT += core concurrent testlib`，未链接 network/gui/widgets。
- `scripts/check.sh`：本任务未新增套件，12 个套件已由 07a 的清单覆盖（`import`/`importzip` 已带 `QT_QPA_PLATFORM=offscreen`）；无需追加行。本任务未运行 `scripts/check.sh` 全量（按分工由主流程执行）。

## 范围外最小改动

- `tests/tst_settingscontroller.cpp`、`tests/tst_modscontroller.cpp`：仅将 `QApplication`/`#include <QApplication>` 改为 `QGuiApplication`/`#include <QGuiApplication>`。原因：移除 `settingscontroller.pro`/`modscontroller.pro` 的 `widgets` 后，这两个测试主函数不能再用 `QApplication`；未改动任何用例逻辑。
- 其他产品文件、`launcher.pro`、`scripts/check.sh`、`qml/` 未由本任务修改（07a 的改动见 `git status`）。

## 遗留缺口 / 风险

1. **登录失败「可复制诊断」**：旧 Home 把微软登录失败原因并入整页可复制诊断；新架构中登录失败由 `AccountsController::failureText()/failureSuggestion()` 展示，没有复制接口。启动/就绪失败仍通过 `InstancesController::copyDiagnosticsToClipboard()` 复制并在 `tst_mirror_auth` A/C 与 `tst_instancescontroller` 验证脱敏。若需保留登录诊断复制，需要在 `AccountsController` 增加方法并由 AccountsPage 接入（不在本工单测试迁移范围）。
2. **检查详情 QDialog**：旧 Home 的「详情」弹窗改为 HomePage 的「问题与诊断」文本（`diagnosticsText`）；`tst_instancescontroller::failedLaunchKeepsWindowWithRedactedDiagnostics` 与 `tst_mirror_auth` 覆盖文本/复制脱敏，但 QML 中展开/复制按钮的点击链路由 `tst_instancesqml` 的页面绑定断言间接覆盖，未做 offscreen 点击。
3. **占位页重试成功路径**：`tst_qmlshell` 验证了缺失页上「重试」会重新触发加载并回到占位；「瞬时失败后重试成功加载真实页面」未单独构造（真实页面加载由 `shellNavigationAndLazyLoading` 等覆盖）。`retryPage()` 清空 `pageLoadPending` 后会自动重载，若后续产品改动该时序，需要补该场景。
4. **安装完成 → 首页自动检查/启动的联动**：旧 Home 由 `installedVersion()` 自动填目录并检查；删除 CatalogDialog 后该联动在 QML/控制器交互层（`tst_qmlshell::installFailureRecoveryAndLaunchHome` 覆盖安装完成后的启动入口）。`tst_mirror_auth` 以显式 `chooseVersion` 衔接下载与启动，不模拟页面导航。
5. **真实微软登录联测**：本套件全部使用虚构凭据与可控响应；真实接入资格下的联测仍按工单 35 的真实验证验收。
6. **并发联调**：本记录基于 07a 在 2026-12-25 22:45–22:52 写入的产品代码；若之后 `Main.qml`、`AppController`、`auth.h` 或 `import.*` 再改动，需重跑 `tst_qmlshell`、`tst_quit`、`tst_import*`、`tst_mirror_auth`。
7. **平台限制**：`tst_mirror_auth` 的启动/脱敏用例依赖 POSIX 假 Java 脚本，非 Linux 平台按原样 `QSKIP`；Windows/macOS 仅保证可编译（未在本机交叉构建这些测试）。
8. **Import 下载补齐的边界**：`descriptorOnlyZipPreparedThroughController` 注入假 fetch/download 验证声明地址、落盘与失败路径；真实网络下载与校验失败路径由 `tst_importzip::declaredContentThatFailsVerificationBlocksImport` 与 `tst_download* `覆盖，未在 `tst_importcontroller` 重复真实网络测试。
