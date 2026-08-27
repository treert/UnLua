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

#pragma once

#include "CoreMinimal.h"

struct FAssetData;

/**
 * 内容浏览器右键菜单扩展：为蓝图资产添加"导出蓝图JSON信息"菜单项。
 * 通过 FContentBrowserModule::GetAllAssetViewContextMenuExtenders() 注册。
 */
class FUnLuaBlueprintExportContextMenu
{
public:
    /** 注册右键菜单扩展，返回 DelegateHandle 用于后续注销 */
    static FDelegateHandle RegisterContextMenu();

    /** 注销右键菜单扩展 */
    static void UnregisterContextMenu(FDelegateHandle& Handle);

private:
    /** 菜单扩展回调：构建右键菜单项 */
    static TSharedRef<FExtender> OnExtendContentBrowserAssetSelectionMenu(const TArray<FAssetData>& SelectedAssets);

    /** 执行导出操作 */
    static void ExecuteExportBlueprints(TArray<FAssetData> SelectedAssets);

    /** 执行导出蓝图JSON并生成Lua注释文件 */
    static void ExecuteExportBlueprintLua(TArray<FAssetData> SelectedAssets);
};
