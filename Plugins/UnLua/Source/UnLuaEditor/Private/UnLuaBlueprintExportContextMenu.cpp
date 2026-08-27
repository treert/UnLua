// Tencent is pleased to support the open source community by making UnLua available.
// 
// Copyright (C) 2019 THL A29 Limited, a Tencent company. All rights reserved.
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

#include "UnLuaBlueprintExportContextMenu.h"
#include "UnLuaBlueprintExportHelper.h"
#include "ContentBrowserModule.h"
#include "Engine/Blueprint.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "HAL/PlatformProcess.h"

#define LOCTEXT_NAMESPACE "UnLuaBlueprintExportContextMenu"

DEFINE_LOG_CATEGORY_STATIC(LogUnLuaBPContextMenu, Log, All);

FDelegateHandle FUnLuaBlueprintExportContextMenu::RegisterContextMenu()
{
    FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
    TArray<FContentBrowserMenuExtender_SelectedAssets>& AssetExtenderDelegates = ContentBrowserModule.GetAllAssetViewContextMenuExtenders();

    AssetExtenderDelegates.Add(FContentBrowserMenuExtender_SelectedAssets::CreateStatic(&FUnLuaBlueprintExportContextMenu::OnExtendContentBrowserAssetSelectionMenu));

    return AssetExtenderDelegates.Last().GetHandle();
}

void FUnLuaBlueprintExportContextMenu::UnregisterContextMenu(FDelegateHandle& Handle)
{
    if (!Handle.IsValid())
    {
        return;
    }

    FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
    TArray<FContentBrowserMenuExtender_SelectedAssets>& AssetExtenderDelegates = ContentBrowserModule.GetAllAssetViewContextMenuExtenders();

    AssetExtenderDelegates.RemoveAll([&Handle](const FContentBrowserMenuExtender_SelectedAssets& Delegate)
    {
        return Delegate.GetHandle() == Handle;
    });

    Handle.Reset();
}

TSharedRef<FExtender> FUnLuaBlueprintExportContextMenu::OnExtendContentBrowserAssetSelectionMenu(const TArray<FAssetData>& SelectedAssets)
{
    TSharedRef<FExtender> Extender(new FExtender());

    // 检查选中的资产中是否包含蓝图类型
    bool bHasBlueprint = false;
    for (const FAssetData& AssetData : SelectedAssets)
    {
        // 通过 AssetClass 名称判断（资产可能未加载）
        FName AssetClassName = AssetData.AssetClass;
        if (AssetClassName == UBlueprint::StaticClass()->GetFName() ||
            AssetClassName == FName(TEXT("Blueprint")) ||
            AssetClassName == FName(TEXT("WidgetBlueprint")) ||
            AssetClassName == FName(TEXT("AnimBlueprint")))
        {
            bHasBlueprint = true;
            break;
        }
    }

    if (!bHasBlueprint)
    {
        return Extender;
    }

    // 在 "CommonAssetActions" 后添加菜单扩展
    Extender->AddMenuExtension(
        "CommonAssetActions",
        EExtensionHook::After,
        nullptr,
        FMenuExtensionDelegate::CreateLambda([SelectedAssets](FMenuBuilder& MenuBuilder)
        {
            MenuBuilder.AddSubMenu(
                LOCTEXT("UnLuaSubMenu", "UnLua"),
                LOCTEXT("UnLuaSubMenu_Tooltip", "UnLua 蓝图工具"),
                FNewMenuDelegate::CreateLambda([SelectedAssets](FMenuBuilder& SubMenuBuilder)
                {
                    SubMenuBuilder.AddMenuEntry(
                        LOCTEXT("ExportBlueprintJson", "导出蓝图JSON信息"),
                        LOCTEXT("ExportBlueprintJson_Tooltip", "将选中蓝图的结构信息导出为JSON文件到 Saved/UnLuaBlueprintExport/ 目录"),
                        FSlateIcon(),
                        FUIAction(FExecuteAction::CreateStatic(&FUnLuaBlueprintExportContextMenu::ExecuteExportBlueprints, SelectedAssets))
                    );
                    SubMenuBuilder.AddMenuEntry(
                        LOCTEXT("ExportBlueprintLua", "导出蓝图Lua注释"),
                        LOCTEXT("ExportBlueprintLua_Tooltip", "导出蓝图JSON并调用 Python 脚本生成 Lua 注释文件"),
                        FSlateIcon(),
                        FUIAction(FExecuteAction::CreateStatic(&FUnLuaBlueprintExportContextMenu::ExecuteExportBlueprintLua, SelectedAssets))
                    );
                })
            );
        })
    );

    return Extender;
}

void FUnLuaBlueprintExportContextMenu::ExecuteExportBlueprints(TArray<FAssetData> SelectedAssets)
{
    // 输出目录
    FString OutputDir = FPaths::ProjectSavedDir() / TEXT("UnLuaBlueprintExportOneFile");

    // 构建根 JSON 对象，将所有蓝图信息合并到同一个文件
    TSharedPtr<FJsonObject> RootJson = MakeShareable(new FJsonObject());
    TArray<TSharedPtr<FJsonValue>> BlueprintArray;

    int32 ExportedCount = 0;
    int32 SkippedCount = 0;
    FString FirstBlueprintName;

    for (const FAssetData& AssetData : SelectedAssets)
    {
        // 检查是否为蓝图类型
        FName AssetClassName = AssetData.AssetClass;
        bool bIsBlueprint = (AssetClassName == UBlueprint::StaticClass()->GetFName() ||
                             AssetClassName == FName(TEXT("Blueprint")) ||
                             AssetClassName == FName(TEXT("WidgetBlueprint")) ||
                             AssetClassName == FName(TEXT("AnimBlueprint")));

        if (!bIsBlueprint)
        {
            continue;
        }

        UE_LOG(LogUnLuaBPContextMenu, Display, TEXT("Processing: %s"), *AssetData.AssetName.ToString());

        // 使用 Helper 导出蓝图数据（不跳过未实现 UnLuaInterface 的蓝图）
        TSharedPtr<FJsonObject> BPJson = FUnLuaBlueprintExportHelper::ExportBlueprintData(AssetData, /*bSkipNonUnLua=*/false);
        if (BPJson.IsValid())
        {
            BlueprintArray.Add(MakeShareable(new FJsonValueObject(BPJson)));
            ExportedCount++;

            // 记录第一个蓝图的名字，用于文件命名
            if (FirstBlueprintName.IsEmpty())
            {
                FirstBlueprintName = AssetData.AssetName.ToString();
            }
        }
        else
        {
            SkippedCount++;
            UE_LOG(LogUnLuaBPContextMenu, Warning, TEXT("导出蓝图失败: %s"), *AssetData.AssetName.ToString());
        }
    }

    // 没有任何蓝图被成功导出
    if (BlueprintArray.Num() == 0)
    {
        FNotificationInfo Info(LOCTEXT("NoBlueprintExported", "未能导出任何蓝图信息"));
        Info.ExpireDuration = 5.0f;
        Info.bFireAndForget = true;
        FSlateNotificationManager::Get().AddNotification(Info);
        return;
    }

    // 组装根 JSON
    RootJson->SetArrayField(TEXT("Blueprints"), BlueprintArray);
    RootJson->SetNumberField(TEXT("ExportedCount"), ExportedCount);
    RootJson->SetNumberField(TEXT("SkippedCount"), SkippedCount);
    RootJson->SetNumberField(TEXT("TotalScanned"), ExportedCount + SkippedCount);
    RootJson->SetStringField(TEXT("ExportTime"), FDateTime::Now().ToString());

    // 以第一个蓝图的名字命名输出文件
    FString OutputPath = OutputDir / FString::Printf(TEXT("%s.json"), *FirstBlueprintName);

    // 保存到文件
    bool bSaveSuccess = FUnLuaBlueprintExportHelper::SaveResultToFile(RootJson, OutputPath);

    // 显示通知
    FNotificationInfo Info(FText::GetEmpty());
    Info.ExpireDuration = 5.0f;
    Info.bUseLargeFont = false;
    Info.bFireAndForget = true;

    if (bSaveSuccess)
    {
        Info.Text = FText::Format(
            LOCTEXT("ExportSuccess", "导出成功（{0} 个蓝图）: {1}"),
            FText::AsNumber(ExportedCount),
            FText::FromString(OutputPath));
        UE_LOG(LogUnLuaBPContextMenu, Display, TEXT("导出成功（%d 个蓝图）: %s"), ExportedCount, *OutputPath);
    }
    else
    {
        Info.Text = FText::Format(
            LOCTEXT("ExportSaveFail", "保存文件失败: {0}"),
            FText::FromString(OutputPath));
        UE_LOG(LogUnLuaBPContextMenu, Error, TEXT("保存文件失败: %s"), *OutputPath);
    }

    FSlateNotificationManager::Get().AddNotification(Info);
}

// 外部声明：在 UnLuaEditor.cpp 中定义的 Python 脚本调用辅助函数
extern bool RunAnnotatePythonScript(const FString& JsonPath);

void FUnLuaBlueprintExportContextMenu::ExecuteExportBlueprintLua(TArray<FAssetData> SelectedAssets)
{
    // 输出目录
    FString OutputDir = FPaths::ProjectSavedDir() / TEXT("UnLuaBlueprintExportOneFile");

    int32 SuccessCount = 0;
    int32 FailCount = 0;
    int32 JsonFailCount = 0;

    for (const FAssetData& AssetData : SelectedAssets)
    {
        // 检查是否为蓝图类型
        FName AssetClassName = AssetData.AssetClass;
        bool bIsBlueprint = (AssetClassName == UBlueprint::StaticClass()->GetFName() ||
                             AssetClassName == FName(TEXT("Blueprint")) ||
                             AssetClassName == FName(TEXT("WidgetBlueprint")) ||
                             AssetClassName == FName(TEXT("AnimBlueprint")));

        if (!bIsBlueprint)
        {
            continue;
        }

        UE_LOG(LogUnLuaBPContextMenu, Display, TEXT("[ExportLua] Processing: %s"), *AssetData.AssetName.ToString());

        // 导出蓝图数据为 JSON
        TSharedPtr<FJsonObject> BPJson = FUnLuaBlueprintExportHelper::ExportBlueprintData(AssetData, /*bSkipNonUnLua=*/false);
        if (!BPJson.IsValid())
        {
            JsonFailCount++;
            UE_LOG(LogUnLuaBPContextMenu, Warning, TEXT("[ExportLua] 导出蓝图JSON失败: %s"), *AssetData.AssetName.ToString());
            continue;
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

        FString OutputPath = OutputDir / FString::Printf(TEXT("%s.json"), *AssetData.AssetName.ToString());

        if (!FUnLuaBlueprintExportHelper::SaveResultToFile(RootJson, OutputPath))
        {
            JsonFailCount++;
            UE_LOG(LogUnLuaBPContextMenu, Error, TEXT("[ExportLua] 保存JSON文件失败: %s"), *OutputPath);
            continue;
        }

        // 调用 Python 脚本生成 Lua 注释
        if (RunAnnotatePythonScript(OutputPath))
        {
            SuccessCount++;
        }
        else
        {
            FailCount++;
        }
    }

    // 显示汇总通知
    FNotificationInfo Info(FText::GetEmpty());
    Info.ExpireDuration = 5.0f;
    Info.bFireAndForget = true;

    if (SuccessCount > 0 && FailCount == 0 && JsonFailCount == 0)
    {
        Info.Text = FText::Format(
            LOCTEXT("ExportLuaAllSuccess", "Lua 注释生成成功（{0} 个蓝图）"),
            FText::AsNumber(SuccessCount));
    }
    else
    {
        Info.Text = FText::Format(
            LOCTEXT("ExportLuaSummary", "Lua 注释生成完成: 成功 {0}, 脚本失败 {1}, JSON失败 {2}"),
            FText::AsNumber(SuccessCount),
            FText::AsNumber(FailCount),
            FText::AsNumber(JsonFailCount));
    }

    FSlateNotificationManager::Get().AddNotification(Info);
}

#undef LOCTEXT_NAMESPACE
