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

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

class UBlueprint;
class UClass;
struct FAssetData;

/**
 * 蓝图导出工具类，提供蓝图信息导出的静态方法。
 * 供 UUnLuaBlueprintExportCommandlet 和右键菜单导出功能共同复用。
 */
class FUnLuaBlueprintExportHelper
{
public:
    /**
     * 导出单个蓝图的数据为 JSON 对象。
     * @param AssetData 蓝图资产数据
     * @param bSkipNonUnLua 若为 true，未实现 UnLuaInterface 的蓝图将返回 nullptr（Commandlet 模式）；
     *                      若为 false，仍导出基本信息，LuaModule 为空，HasLuaBinding 为 false（右键菜单模式）
     * @return 蓝图信息的 JSON 对象，失败时返回 nullptr
     */
    static TSharedPtr<FJsonObject> ExportBlueprintData(const FAssetData& AssetData, bool bSkipNonUnLua = true);

    /** 获取蓝图绑定的 Lua 模块名（通过 GetModuleName）
     * @param OutDefinesGetModuleName 若非空，输出当前类是否直接定义了 GetModuleName 函数（而非继承自父类）
     */
    static FString GetLuaModuleName(UClass* BlueprintClass, bool* OutDefinesGetModuleName = nullptr);

    /** 收集蓝图类的属性信息 */
    static TArray<TSharedPtr<FJsonValue>> CollectProperties(UClass* BlueprintClass);

    /** 收集蓝图类的函数信息 */
    static TArray<TSharedPtr<FJsonValue>> CollectFunctions(UClass* BlueprintClass);

    /** 收集蓝图类的事件信息（BlueprintImplementableEvent、Multicast Delegates） */
    static TArray<TSharedPtr<FJsonValue>> CollectEvents(UClass* BlueprintClass);

    /** 收集蓝图的组件信息（来自 SimpleConstructionScript） */
    static TArray<TSharedPtr<FJsonValue>> CollectComponents(UBlueprint* Blueprint);

    /** 将 JSON 对象保存到文件 */
    static bool SaveResultToFile(const TSharedPtr<FJsonObject>& RootJson, const FString& OutputPath);

private:
    /** 收集函数的参数信息（复用于 CollectFunctions、CollectEvents 和多播委托） */
    static TArray<TSharedPtr<FJsonValue>> CollectFunctionParams(UFunction* Func, FString* OutReturnType = nullptr);
};
