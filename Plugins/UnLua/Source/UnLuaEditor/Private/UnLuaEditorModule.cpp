// Tencent is pleased to support the open source community by making UnLua available.
// 
// Copyright (C) 2019 Tencent. All rights reserved.
//
// Licensed under the MIT License (the "License"); 
// you may not use this file except in compliance with the License. You may obtain a copy of the License at
//
// http://opensource.org/licenses/MIT
//
// Unless required by applicable law or agreed to in writing, 
// software distributed under the License is distributed on an "AS IS" BASIS, 
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. 
// See the License for the specific language governing permissions and limitations under the License.

#include "Compat/UObjectHash.h"
#include "UnLuaEditorStyle.h"
#include "UnLuaEditorCommands.h"
#include "Misc/CoreDelegates.h"
#include "Editor.h"
#include "BlueprintEditorModule.h"
#include "UnLuaIntelliSenseGenerator.h"
#include "UnLua.h"
#include "ISettingsModule.h"
#include "ISettingsSection.h"
#include "UnLuaEditorSettings.h"
#include "UnLuaEditorFunctionLibrary.h"
#include "UnLuaFunctionLibrary.h"
#include "Kismet2/DebuggerCommands.h"
#include "Interfaces/IMainFrameModule.h"
#include "Interfaces/IPluginManager.h"
#include "Settings/ProjectPackagingSettings.h"
#include "Toolbars/AnimationBlueprintToolbar.h"
#include "Toolbars/BlueprintToolbar.h"
#include "Toolbars/MainMenuToolbar.h"
#if ENGINE_MAJOR_VERSION > 4
#include "UObject/ObjectSaveContext.h"
#endif

#include "Misc/FileHelper.h"
#include "Misc/MonitoredProcess.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "HAL/PlatformProcess.h"

#define LOCTEXT_NAMESPACE "FUnLuaEditorModule"

// 导出蓝图JSON信息到 Saved/UnLuaBlueprintExport/ 目录
static void ExportBlueprintJsonFile(UBlueprint *Blueprint)
{
    if (!Blueprint)
    {
        return;
    }

    FAssetData AssetData(Blueprint);
    TSharedPtr<FJsonObject> BPJson = FUnLuaBlueprintExportHelper::ExportBlueprintData(AssetData, /*bSkipNonUnLua=*/false);

    FNotificationInfo Info(FText::GetEmpty());
    Info.ExpireDuration = 5.0f;
    Info.bFireAndForget = true;

    if (!BPJson.IsValid())
    {
        Info.Text = FText::Format(
            NSLOCTEXT("UnLuaEditor", "ExportBPJsonFail", "导出蓝图JSON失败: {0}"),
            FText::FromString(Blueprint->GetName()));
        FSlateNotificationManager::Get().AddNotification(Info);
        return;
    }

    // 构建根 JSON（与右键菜单保持一致的格式）
    TSharedPtr<FJsonObject> RootJson = MakeShareable(new FJsonObject());
    TArray<TSharedPtr<FJsonValue>> BlueprintArray;
    BlueprintArray.Add(MakeShareable(new FJsonValueObject(BPJson)));
    RootJson->SetArrayField(TEXT("Blueprints"), BlueprintArray);
    RootJson->SetNumberField(TEXT("ExportedCount"), 1);
    RootJson->SetNumberField(TEXT("SkippedCount"), 0);
    RootJson->SetNumberField(TEXT("TotalScanned"), 1);
    RootJson->SetStringField(TEXT("ExportTime"), FDateTime::Now().ToString());

    FString OutputDir = FPaths::ProjectSavedDir() / TEXT("UnLuaBlueprintExportOneFile");
    FString OutputPath = OutputDir / FString::Printf(TEXT("%s.json"), *Blueprint->GetName());

    if (FUnLuaBlueprintExportHelper::SaveResultToFile(RootJson, OutputPath))
    {
        Info.Text = FText::Format(
            NSLOCTEXT("UnLuaEditor", "ExportBPJsonSuccess", "导出成功: {0}"),
            FText::FromString(OutputPath));
    }
    else
    {
        Info.Text = FText::Format(
            NSLOCTEXT("UnLuaEditor", "ExportBPJsonSaveFail", "保存文件失败: {0}"),
            FText::FromString(OutputPath));
    }

    FSlateNotificationManager::Get().AddNotification(Info);
}

DEFINE_LOG_CATEGORY_STATIC(LogUnLuaEditor, Log, All);

// 调用 annotate_bp_to_lua.py 脚本生成 Lua 注释文件
// 该函数供工具栏和右键菜单共同调用
bool RunAnnotatePythonScript(const FString& JsonPath)
{
    // 拼接脚本绝对路径
    FString ScriptPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("UEAnnotation/UnLuaTool/annotate_bp_to_lua.py"));

    // 检查脚本文件是否存在
    if (!FPaths::FileExists(ScriptPath))
    {
        FNotificationInfo Info(FText::Format(
            NSLOCTEXT("UnLuaEditor", "ScriptNotFound", "Python 脚本不存在: {0}"),
            FText::FromString(ScriptPath)));
        Info.ExpireDuration = 5.0f;
        Info.bFireAndForget = true;
        FSlateNotificationManager::Get().AddNotification(Info);
        UE_LOG(LogUnLuaEditor, Error, TEXT("annotate_bp_to_lua.py 脚本不存在: %s"), *ScriptPath);
        return false;
    }

    // 构建命令行参数
    FString FullJsonPath = FPaths::ConvertRelativePathToFull(JsonPath);
    FString Args = FString::Printf(TEXT("\"%s\" --json \"%s\" --real --force"), *ScriptPath, *FullJsonPath);

    UE_LOG(LogUnLuaEditor, Display, TEXT("执行 Python 脚本: python %s"), *Args);

    // 使用 FPlatformProcess::CreateProc 启动 Python 进程
    FString PythonExe = TEXT("python");
    void* ReadPipe = nullptr;
    void* WritePipe = nullptr;
    FPlatformProcess::CreatePipe(ReadPipe, WritePipe);

    FProcHandle ProcHandle = FPlatformProcess::CreateProc(
        *PythonExe,
        *Args,
        false,   // bLaunchDetached
        true,    // bLaunchHidden
        true,    // bLaunchReallyHidden
        nullptr, // OutProcessID
        0,       // PriorityModifier
        nullptr, // OptionalWorkingDirectory
        WritePipe,
        ReadPipe
    );

    if (!ProcHandle.IsValid())
    {
        FPlatformProcess::ClosePipe(ReadPipe, WritePipe);
        FNotificationInfo Info(NSLOCTEXT("UnLuaEditor", "PythonLaunchFail", "启动 Python 进程失败，请检查 Python 环境是否已安装"));
        Info.ExpireDuration = 5.0f;
        Info.bFireAndForget = true;
        FSlateNotificationManager::Get().AddNotification(Info);
        UE_LOG(LogUnLuaEditor, Error, TEXT("启动 Python 进程失败，请检查 python 命令是否可用"));
        return false;
    }

    // 等待进程完成（超时 30 秒）
    double StartTime = FPlatformTime::Seconds();
    const double TimeoutSeconds = 30.0;
    FString StdOutput;

    while (FPlatformProcess::IsProcRunning(ProcHandle))
    {
        StdOutput += FPlatformProcess::ReadPipe(ReadPipe);

        if (FPlatformTime::Seconds() - StartTime > TimeoutSeconds)
        {
            FPlatformProcess::TerminateProc(ProcHandle);
            FPlatformProcess::ClosePipe(ReadPipe, WritePipe);
            FNotificationInfo Info(NSLOCTEXT("UnLuaEditor", "PythonTimeout", "Python 脚本执行超时（30秒）"));
            Info.ExpireDuration = 5.0f;
            Info.bFireAndForget = true;
            FSlateNotificationManager::Get().AddNotification(Info);
            UE_LOG(LogUnLuaEditor, Error, TEXT("Python 脚本执行超时"));
            return false;
        }

        FPlatformProcess::Sleep(0.1f);
    }

    // 读取剩余输出
    StdOutput += FPlatformProcess::ReadPipe(ReadPipe);

    // 获取返回码
    int32 ReturnCode = -1;
    FPlatformProcess::GetProcReturnCode(ProcHandle, &ReturnCode);
    FPlatformProcess::ClosePipe(ReadPipe, WritePipe);

    // 输出到 UE 日志
    if (!StdOutput.IsEmpty())
    {
        UE_LOG(LogUnLuaEditor, Display, TEXT("Python 脚本输出:\n%s"), *StdOutput);
    }

    if (ReturnCode != 0)
    {
        UE_LOG(LogUnLuaEditor, Error, TEXT("Python 脚本执行失败，返回码: %d"), ReturnCode);
        return false;
    }

    UE_LOG(LogUnLuaEditor, Display, TEXT("Python 脚本执行成功"));
    return true;
}

// 导出蓝图JSON并调用 Python 脚本生成 Lua 注释文件
static void ExportBlueprintLuaFile(UBlueprint *Blueprint)
{
    if (!Blueprint)
    {
        return;
    }

    FAssetData AssetData(Blueprint);
    TSharedPtr<FJsonObject> BPJson = FUnLuaBlueprintExportHelper::ExportBlueprintData(AssetData, /*bSkipNonUnLua=*/false);

    if (!BPJson.IsValid())
    {
        FNotificationInfo Info(FText::Format(
            NSLOCTEXT("UnLuaEditor", "ExportLuaJsonFail", "导出蓝图JSON失败: {0}"),
            FText::FromString(Blueprint->GetName())));
        Info.ExpireDuration = 5.0f;
        Info.bFireAndForget = true;
        FSlateNotificationManager::Get().AddNotification(Info);
        return;
    }

    // 构建根 JSON
    TSharedPtr<FJsonObject> RootJson = MakeShareable(new FJsonObject());
    TArray<TSharedPtr<FJsonValue>> BlueprintArray;
    BlueprintArray.Add(MakeShareable(new FJsonValueObject(BPJson)));
    RootJson->SetArrayField(TEXT("Blueprints"), BlueprintArray);
    RootJson->SetNumberField(TEXT("ExportedCount"), 1);
    RootJson->SetNumberField(TEXT("SkippedCount"), 0);
    RootJson->SetNumberField(TEXT("TotalScanned"), 1);
    RootJson->SetStringField(TEXT("ExportTime"), FDateTime::Now().ToString());

    FString OutputDir = FPaths::ProjectSavedDir() / TEXT("UnLuaBlueprintExportOneFile");
    FString OutputPath = OutputDir / FString::Printf(TEXT("%s.json"), *Blueprint->GetName());

    if (!FUnLuaBlueprintExportHelper::SaveResultToFile(RootJson, OutputPath))
    {
        FNotificationInfo Info(FText::Format(
            NSLOCTEXT("UnLuaEditor", "ExportLuaSaveFail", "保存JSON文件失败: {0}"),
            FText::FromString(OutputPath)));
        Info.ExpireDuration = 5.0f;
        Info.bFireAndForget = true;
        FSlateNotificationManager::Get().AddNotification(Info);
        return;
    }

    // 调用 Python 脚本生成 Lua 注释
    FNotificationInfo Info(FText::GetEmpty());
    Info.ExpireDuration = 5.0f;
    Info.bFireAndForget = true;

    if (RunAnnotatePythonScript(OutputPath))
    {
        Info.Text = FText::Format(
            NSLOCTEXT("UnLuaEditor", "ExportLuaSuccess", "Lua 注释生成成功: {0}"),
            FText::FromString(Blueprint->GetName()));
    }
    else
    {
        Info.Text = FText::Format(
            NSLOCTEXT("UnLuaEditor", "ExportLuaScriptFail", "Lua 注释生成失败: {0}"),
            FText::FromString(Blueprint->GetName()));
    }

    FSlateNotificationManager::Get().AddNotification(Info);
}

class FUnLuaEditorModule : public IModuleInterface
{
public:
    FUnLuaEditorModule()
    {
    }

    virtual void StartupModule() override
    {
        Style = FUnLuaEditorStyle::GetInstance();

        FUnLuaEditorCommands::Register();

        FCoreDelegates::OnPostEngineInit.AddRaw(this, &FUnLuaEditorModule::OnPostEngineInit);

        MainMenuToolbar = MakeShareable(new FMainMenuToolbar);
        BlueprintToolbar = MakeShareable(new FBlueprintToolbar);
        AnimationBlueprintToolbar = MakeShareable(new FAnimationBlueprintToolbar);

        UUnLuaEditorFunctionLibrary::WatchScriptDirectory();

#if ENGINE_MAJOR_VERSION > 4
        UPackage::PreSavePackageWithContextEvent.AddRaw(this, &FUnLuaEditorModule::OnPackageSavingWithContext);
        UPackage::PackageSavedWithContextEvent.AddRaw(this, &FUnLuaEditorModule::OnPackageSavedWithContext);
#else
        UPackage::PreSavePackageEvent.AddRaw(this, &FUnLuaEditorModule::OnPackageSaving);
        UPackage::PackageSavedEvent.AddRaw(this, &FUnLuaEditorModule::OnPackageSaved);
#endif
        SetupPackagingSettings();
    }

    virtual void ShutdownModule() override
    {
        FUnLuaEditorCommands::Unregister();
        FCoreDelegates::OnPostEngineInit.RemoveAll(this);
        UnregisterSettings();

#if ENGINE_MAJOR_VERSION > 4
        UPackage::PreSavePackageWithContextEvent.RemoveAll(this);
        UPackage::PackageSavedWithContextEvent.RemoveAll(this);
#else
        UPackage::PreSavePackageEvent.RemoveAll(this);
        UPackage::PackageSavedEvent.RemoveAll(this);
#endif
    }

private:
    void OnPostEngineInit()
    {
        RegisterSettings();

        if (!GEditor)
        {
            // Loading MainFrame module with '-game' is not supported
            return;
        }

        MainMenuToolbar->Initialize();
        BlueprintToolbar->Initialize();
        AnimationBlueprintToolbar->Initialize();
        FUnLuaIntelliSenseGenerator::Get()->Initialize();

        // add by om
        FBlueprintEditorModule &BlueprintEditorModule = FModuleManager::LoadModuleChecked<FBlueprintEditorModule>("Kismet");
        BlueprintEditorModule.GetMenuExtensibilityManager()->GetExtenderDelegates().Add(FAssetEditorExtender::CreateRaw(this, &FUnLuaEditorModule::GetBlueprintToolbarExtender));

        FAnimationBlueprintEditorModule &AnimationBlueprintEditorModule = FModuleManager::LoadModuleChecked<FAnimationBlueprintEditorModule>("AnimationBlueprintEditor");
        AnimationBlueprintEditorModule.GetAllAnimationBlueprintEditorToolbarExtenders().Add(IAnimationBlueprintEditorModule::FAnimationBlueprintEditorToolbarExtender::CreateRaw(this, &FUnLuaEditorModule::GetAnimationBlueprintToolbarExtender));

        IMainFrameModule& MainFrameModule = FModuleManager::LoadModuleChecked<IMainFrameModule>(TEXT("MainFrame"));
        MainFrameModule.OnMainFrameCreationFinished().AddRaw(this, &FUnLuaEditorModule::OnMainFrameCreationFinished);
    }

    TSharedRef<FExtender> GetBlueprintToolbarExtender(const TSharedRef<FUICommandList> CommandList, const TArray<UObject*> ContextSensitiveObjects)
    {
        // add buttons to blueprint editor toolbar
        UBlueprint *Blueprint = ContextSensitiveObjects.Num() < 1 ? nullptr : Cast<UBlueprint>(ContextSensitiveObjects[0]);
        TSharedPtr<class FUICommandList> NewCommandList = MakeShareable(new FUICommandList);
        NewCommandList->MapAction(FUnLuaEditorCommands::Get().ExportBlueprintJson, FExecuteAction::CreateLambda([Blueprint]() { ExportBlueprintJsonFile(Blueprint); }), FCanExecuteAction());
        NewCommandList->MapAction(FUnLuaEditorCommands::Get().ExportBlueprintLua, FExecuteAction::CreateLambda([Blueprint]() { ExportBlueprintLuaFile(Blueprint); }), FCanExecuteAction());
        TSharedRef<FExtender> ToolbarExtender(new FExtender());
        ToolbarExtender->AddToolBarExtension("Debugging", EExtensionHook::After, NewCommandList, FToolBarExtensionDelegate::CreateRaw(this, &FUnLuaEditorModule::AddToolbarExtension));
        return ToolbarExtender;
    }

    TSharedRef<FExtender> GetAnimationBlueprintToolbarExtender(const TSharedRef<FUICommandList> CommandList, TSharedRef<IAnimationBlueprintEditor> InAnimationBlueprintEditor)
    {
        // add buttons to animation blueprint editor toolbar
        UAnimBlueprint *AnimBlueprint = InAnimationBlueprintEditor->GetPersonaToolkit()->GetAnimBlueprint();
        TSharedPtr<class FUICommandList> NewCommandList = MakeShareable(new FUICommandList);
        NewCommandList->MapAction(FUnLuaEditorCommands::Get().ExportBlueprintJson, FExecuteAction::CreateLambda([AnimBlueprint]() { ExportBlueprintJsonFile(AnimBlueprint); }), FCanExecuteAction());
        NewCommandList->MapAction(FUnLuaEditorCommands::Get().ExportBlueprintLua, FExecuteAction::CreateLambda([AnimBlueprint]() { ExportBlueprintLuaFile(AnimBlueprint); }), FCanExecuteAction());
        TSharedRef<FExtender> ToolbarExtender(new FExtender());
        ToolbarExtender->AddToolBarExtension("Debugging", EExtensionHook::After, NewCommandList, FToolBarExtensionDelegate::CreateRaw(this, &FUnLuaEditorModule::AddToolbarExtension));
        return ToolbarExtender;
    }

    void OnMainFrameCreationFinished(TSharedPtr<SWindow> InRootWindow, bool bIsNewProjectWindow)
    {
        // register default key input to 'HotReload' Lua
        FPlayWorldCommands::GlobalPlayWorldActions->MapAction(
            FUnLuaEditorCommands::Get().HotReload, FExecuteAction::CreateStatic(UUnLuaFunctionLibrary::HotReload), FCanExecuteAction());
    }

    void AddToolbarExtension(FToolBarBuilder &ToolbarBuilder)
    {
        const FUnLuaEditorCommands &Commands = FUnLuaEditorCommands::Get();
        ToolbarBuilder.BeginSection(NAME_None);
        ToolbarBuilder.AddToolBarButton(Commands.ExportBlueprintJson);
        ToolbarBuilder.AddToolBarButton(Commands.ExportBlueprintLua);
        ToolbarBuilder.EndSection();
    }

    void RegisterSettings() const
    {
        ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings");
        if (SettingsModule)
        {
            const TSharedPtr<ISettingsSection> Section = SettingsModule->RegisterSettings("Project", "Plugins", "UnLua Editor",
                                                                                          LOCTEXT("UnLuaEditorSettingsName", "UnLua Editor"),
                                                                                          LOCTEXT("UnLuaEditorSettingsDescription", "UnLua Editor Settings"),
                                                                                          GetMutableDefault<UUnLuaEditorSettings>());
            Section->OnModified().BindRaw(this, &FUnLuaEditorModule::OnSettingsModified);
        }
    }

    void UnregisterSettings() const
    {
        ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>("Settings");
        if (SettingsModule)
            SettingsModule->UnregisterSettings("Project", "Plugins", "UnLua Editor");
    }

    bool OnSettingsModified() const
    {
        const auto BuildFile = IPluginManager::Get().FindPlugin(TEXT("UnLua"))->GetBaseDir() / "Source/UnLua/UnLua.Build.cs";
        auto& FileManager = IFileManager::Get();
        if (FileManager.FileExists(*BuildFile))
            FileManager.SetTimeStamp(*BuildFile, FDateTime::UtcNow());
        return true;
    }

#if ENGINE_MAJOR_VERSION > 4
    void OnPackageSavingWithContext(UPackage* Package, FObjectPreSaveContext Context)
    {
        OnPackageSaving(Package);
    }

    void OnPackageSavedWithContext(const FString& PackageFileName, UPackage* Package, FObjectPostSaveContext Context)
    {
        OnPackageSaved(PackageFileName, Package);
    }
#endif

    void OnPackageSaving(UPackage* Package)
    {
        if (!GEditor || !GEditor->PlayWorld)
            return;

        ForEachObjectWithPackage(Package, [this, Package](UObject* Object)
        {
            const auto Class = Cast<UClass>(Object);
            if (!Class || Class->GetName().StartsWith(TEXT("SKEL_")) || Class->GetName().StartsWith(TEXT("REINST_")))
                return true;
            SuspendedPackages.Add(Package, Class);
            return false;
        }, false);

        for (const auto Pair : SuspendedPackages)
            ULuaFunction::SuspendOverrides(Pair.Value);
    }

    void OnPackageSaved(const FString& PackageFileName, UObject* Outer)
    {
        if (!GEditor || !GEditor->PlayWorld)
            return;

        UPackage* Package = (UPackage*)Outer;
        if (SuspendedPackages.Contains(Package))
        {
            ULuaFunction::ResumeOverrides(SuspendedPackages[Package]);
            SuspendedPackages.Remove(Package);
        }
    }

    void SetupPackagingSettings()
    {
        auto ScriptPaths = TArray<FString>{TEXT("Script"), TEXT("../Plugins/UnLua/Content/Script")};

        const auto Plugins = IPluginManager::Get().GetEnabledPlugins();
        for (const auto Plugin : Plugins)
        {
            if (!Plugin->CanContainContent())
                continue;

            const auto ContentDir = Plugin->GetContentDir();
            if (!ContentDir.Contains("UnLuaExtensions"))
                continue;

            auto ScriptPath = ContentDir / "Script";
            if (!FPaths::DirectoryExists(ScriptPath))
                continue;

            if (FPaths::MakePathRelativeTo(ScriptPath, *FPaths::ProjectContentDir()))
                ScriptPaths.Add(ScriptPath);
        }

        const auto PackagingSettings = GetMutableDefault<UProjectPackagingSettings>();
        bool bModified = false;
        auto Exists = [&](const auto Path)
        {
            for (const auto& DirPath : PackagingSettings->DirectoriesToAlwaysStageAsUFS)
            {
                if (DirPath.Path == Path)
                    return true;
            }
            return false;
        };

        for (auto& ScriptPath : ScriptPaths)
        {
            if (Exists(ScriptPath))
                continue;

            FDirectoryPath DirectoryPath;
            DirectoryPath.Path = ScriptPath;
            PackagingSettings->DirectoriesToAlwaysStageAsUFS.Add(DirectoryPath);
            bModified = true;
        }

        if (bModified)
        {
#if ENGINE_MAJOR_VERSION >= 5
            PackagingSettings->TryUpdateDefaultConfigFile();
#else
            PackagingSettings->UpdateDefaultConfigFile();
#endif
        }
    }

    TSharedPtr<FBlueprintToolbar> BlueprintToolbar;
    TSharedPtr<FAnimationBlueprintToolbar> AnimationBlueprintToolbar;
    TSharedPtr<FMainMenuToolbar> MainMenuToolbar;
    TSharedPtr<FUnLuaIntelliSenseGenerator> IntelliSenseGenerator;
    TSharedPtr<ISlateStyle> Style;
    TMap<UPackage*, UClass*> SuspendedPackages;
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FUnLuaEditorModule, UnLuaEditor)
