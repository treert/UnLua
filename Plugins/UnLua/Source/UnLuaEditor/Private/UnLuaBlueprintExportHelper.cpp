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

#include "UnLuaBlueprintExportHelper.h"
#include "UnLuaInterface.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/FileHelper.h"

DEFINE_LOG_CATEGORY_STATIC(LogUnLuaBPExportHelper, Log, All);

// 获取类的完整名称：C++ 原生类加前缀（如 A/U），蓝图生成类直接返回 GetName()（已包含 _C 后缀）
static FString GetClassDisplayName(const UClass* InClass)
{
    if (!InClass)
    {
        return FString();
    }
    // 蓝图生成类的 GetName() 已经是完整名称（如 BP_MyActor_C），不需要加前缀
    if (!InClass->HasAnyClassFlags(CLASS_Native))
    {
        return InClass->GetName();
    }
    // C++ 原生类需要加前缀（如 A/U）
    return InClass->GetPrefixCPP() + InClass->GetName();
}

TArray<TSharedPtr<FJsonValue>> FUnLuaBlueprintExportHelper::CollectFunctionParams(UFunction* Func, FString* OutReturnType)
{
    TArray<TSharedPtr<FJsonValue>> ParamsArray;
    if (!Func)
    {
        return ParamsArray;
    }

    for (TFieldIterator<FProperty> ParamIt(Func); ParamIt; ++ParamIt)
    {
        FProperty* Param = *ParamIt;
        if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
        {
            if (OutReturnType)
            {
                *OutReturnType = Param->GetCPPType();
            }
            continue;
        }

        if (Param->HasAnyPropertyFlags(CPF_Parm))
        {
            TSharedPtr<FJsonObject> ParamJson = MakeShareable(new FJsonObject());
            ParamJson->SetStringField(TEXT("Name"), Param->GetName());
            ParamJson->SetStringField(TEXT("Type"), Param->GetCPPType());
            ParamJson->SetBoolField(TEXT("IsOutput"), Param->HasAnyPropertyFlags(CPF_OutParm));
            ParamsArray.Add(MakeShareable(new FJsonValueObject(ParamJson)));
        }
    }

    return ParamsArray;
}

TSharedPtr<FJsonObject> FUnLuaBlueprintExportHelper::ExportBlueprintData(const FAssetData& AssetData, bool bSkipNonUnLua)
{
    // 加载蓝图
    UBlueprint* Blueprint = Cast<UBlueprint>(AssetData.GetAsset());
    if (!Blueprint)
    {
        UE_LOG(LogUnLuaBPExportHelper, Warning, TEXT("Failed to load blueprint: %s"), *AssetData.ObjectPath.ToString());
        return nullptr;
    }

    UClass* BlueprintClass = Blueprint->GeneratedClass;
    if (!BlueprintClass)
    {
        UE_LOG(LogUnLuaBPExportHelper, Warning, TEXT("Blueprint has no generated class: %s"), *AssetData.AssetName.ToString());
        return nullptr;
    }

    // 检查是否实现了 UnLuaInterface
    static UClass* UnLuaInterfaceClass = UUnLuaInterface::StaticClass();
    bool bImplementsUnLua = BlueprintClass->ImplementsInterface(UnLuaInterfaceClass);

    if (!bImplementsUnLua && bSkipNonUnLua)
    {
        UE_LOG(LogUnLuaBPExportHelper, Display, TEXT("Skipping '%s': does not implement UnLuaInterface"), *Blueprint->GetName());
        return nullptr;
    }

    TSharedPtr<FJsonObject> BPJson = MakeShareable(new FJsonObject());

    // 基本信息
    BPJson->SetStringField(TEXT("Name"), Blueprint->GetName());
    BPJson->SetStringField(TEXT("AssetPath"), AssetData.ObjectPath.ToString());
    BPJson->SetStringField(TEXT("ClassName"), GetClassDisplayName(BlueprintClass));

    // 父类
    UClass* ParentClass = BlueprintClass->GetSuperClass();
    if (ParentClass)
    {
        BPJson->SetStringField(TEXT("ParentClass"), GetClassDisplayName(ParentClass));
    }

    // 获取绑定的 Lua 模块名
    bool bDefinesGetModuleName = false;
    FString LuaModule = bImplementsUnLua ? GetLuaModuleName(BlueprintClass, &bDefinesGetModuleName) : FString();
    BPJson->SetStringField(TEXT("LuaModule"), LuaModule);
    BPJson->SetBoolField(TEXT("DefinesGetModuleName"), bDefinesGetModuleName);

    // 收集属性
    BPJson->SetArrayField(TEXT("Properties"), CollectProperties(BlueprintClass));

    // 收集函数
    BPJson->SetArrayField(TEXT("Functions"), CollectFunctions(BlueprintClass));

    // 收集事件
    BPJson->SetArrayField(TEXT("Events"), CollectEvents(BlueprintClass));

    // 收集组件
    BPJson->SetArrayField(TEXT("Components"), CollectComponents(Blueprint));

    return BPJson;
}

FString FUnLuaBlueprintExportHelper::GetLuaModuleName(UClass* BlueprintClass, bool* OutDefinesGetModuleName)
{
    if (OutDefinesGetModuleName)
    {
        *OutDefinesGetModuleName = false;
    }

    if (!BlueprintClass)
    {
        return FString();
    }

    // 检查是否实现了 UnLuaInterface
    static UClass* InterfaceClass = UUnLuaInterface::StaticClass();
    if (!BlueprintClass->ImplementsInterface(InterfaceClass))
    {
        return FString();
    }

    // 查找 GetModuleName 函数
    UFunction* Func = BlueprintClass->FindFunctionByName(FName("GetModuleName"));
    if (!Func)
    {
        return FString();
    }

    // 判断 GetModuleName 是否由当前类直接定义（而非继承自父类）
    if (OutDefinesGetModuleName)
    {
        *OutDefinesGetModuleName = (Func->GetOuterUClass() == BlueprintClass);
    }

    // 确保原生函数已绑定
    if (!Func->GetNativeFunc())
    {
        return FString();
    }

    // 在 CDO（Class Default Object）上调用 GetModuleName
    FString ModuleName;
    UObject* DefaultObject = BlueprintClass->GetDefaultObject();
    if (DefaultObject)
    {
        DefaultObject->UObject::ProcessEvent(Func, &ModuleName);
    }

    return ModuleName;
}

TArray<TSharedPtr<FJsonValue>> FUnLuaBlueprintExportHelper::CollectProperties(UClass* BlueprintClass)
{
    TArray<TSharedPtr<FJsonValue>> PropertiesArray;

    if (!BlueprintClass)
    {
        return PropertiesArray;
    }

    // 仅收集本蓝图定义的属性（不包含从 C++ 基类继承的）
    for (TFieldIterator<FProperty> PropIt(BlueprintClass, EFieldIteratorFlags::ExcludeSuper); PropIt; ++PropIt)
    {
        FProperty* Prop = *PropIt;
        if (!Prop)
        {
            continue;
        }

        TSharedPtr<FJsonObject> PropJson = MakeShareable(new FJsonObject());
        PropJson->SetStringField(TEXT("Name"), Prop->GetName());
        PropJson->SetStringField(TEXT("Type"), Prop->GetCPPType());
        PropJson->SetStringField(TEXT("Category"), Prop->GetMetaData(TEXT("Category")));

        // 同步相关信息
        PropJson->SetBoolField(TEXT("IsReplicated"), Prop->HasAnyPropertyFlags(CPF_Net));
        PropJson->SetBoolField(TEXT("IsPushModelEnable"), Prop->HasAnyPropertyFlags(CPF_BPPushModelBased));

        // tooltip
        PropJson->SetStringField(TEXT("Tooltip"), Prop->GetMetaData(TEXT("ToolTip")));
        
        // 访问修饰符
        bool bIsEditable = Prop->HasAnyPropertyFlags(CPF_Edit);
        bool bIsBlueprintVisible = Prop->HasAnyPropertyFlags(CPF_BlueprintVisible);
        bool bIsBlueprintReadOnly = Prop->HasAnyPropertyFlags(CPF_BlueprintReadOnly);

        PropJson->SetBoolField(TEXT("Editable"), bIsEditable);
        PropJson->SetBoolField(TEXT("BlueprintVisible"), bIsBlueprintVisible);
        PropJson->SetBoolField(TEXT("BlueprintReadOnly"), bIsBlueprintReadOnly);

        // 检查是否为委托属性
        bool bIsDelegate = Prop->IsA<FDelegateProperty>() || Prop->IsA<FMulticastDelegateProperty>();
        PropJson->SetBoolField(TEXT("IsDelegate"), bIsDelegate);

        PropertiesArray.Add(MakeShareable(new FJsonValueObject(PropJson)));
    }

    return PropertiesArray;
}

TArray<TSharedPtr<FJsonValue>> FUnLuaBlueprintExportHelper::CollectFunctions(UClass* BlueprintClass)
{
    TArray<TSharedPtr<FJsonValue>> FunctionsArray;

    if (!BlueprintClass)
    {
        return FunctionsArray;
    }

    for (TFieldIterator<UFunction> FuncIt(BlueprintClass, EFieldIteratorFlags::ExcludeSuper); FuncIt; ++FuncIt)
    {
        UFunction* Func = *FuncIt;
        if (!Func)
        {
            continue;
        }

        // 跳过事件（在 CollectEvents 中单独处理）
        if (Func->HasAnyFunctionFlags(FUNC_BlueprintEvent))
        {
            continue;
        }

        TSharedPtr<FJsonObject> FuncJson = MakeShareable(new FJsonObject());
        FuncJson->SetStringField(TEXT("Name"), Func->GetName());
        FuncJson->SetBoolField(TEXT("IsStatic"), Func->HasAnyFunctionFlags(FUNC_Static));
        FuncJson->SetBoolField(TEXT("IsPure"), Func->HasAnyFunctionFlags(FUNC_BlueprintPure));
        FuncJson->SetBoolField(TEXT("IsCallable"), Func->HasAnyFunctionFlags(FUNC_BlueprintCallable));
        FuncJson->SetBoolField(TEXT("IsNative"), Func->HasAnyFunctionFlags(FUNC_Native));

        // 收集函数参数
        FString ReturnType;
        FuncJson->SetArrayField(TEXT("Parameters"), CollectFunctionParams(Func, &ReturnType));
        FuncJson->SetStringField(TEXT("ReturnType"), ReturnType);

        FunctionsArray.Add(MakeShareable(new FJsonValueObject(FuncJson)));
    }

    return FunctionsArray;
}

TArray<TSharedPtr<FJsonValue>> FUnLuaBlueprintExportHelper::CollectEvents(UClass* BlueprintClass)
{
    TArray<TSharedPtr<FJsonValue>> EventsArray;

    if (!BlueprintClass)
    {
        return EventsArray;
    }

    for (TFieldIterator<UFunction> FuncIt(BlueprintClass, EFieldIteratorFlags::ExcludeSuper); FuncIt; ++FuncIt)
    {
        UFunction* Func = *FuncIt;
        if (!Func)
        {
            continue;
        }

        // 仅收集事件（BlueprintImplementableEvent、BlueprintNativeEvent）
        bool bIsBPEvent = Func->HasAnyFunctionFlags(FUNC_BlueprintEvent);
        if (!bIsBPEvent)
        {
            continue;
        }

        TSharedPtr<FJsonObject> EventJson = MakeShareable(new FJsonObject());
        EventJson->SetStringField(TEXT("Name"), Func->GetName());

        // 判断事件类型
        FString EventType;
        if (Func->HasAnyFunctionFlags(FUNC_Native))
        {
            EventType = TEXT("BlueprintNativeEvent");
        }
        else
        {
            EventType = TEXT("BlueprintImplementableEvent");
        }
        EventJson->SetStringField(TEXT("EventType"), EventType);

        // 收集事件参数
        EventJson->SetArrayField(TEXT("Parameters"), CollectFunctionParams(Func));
        EventsArray.Add(MakeShareable(new FJsonValueObject(EventJson)));
    }

    // 同时收集多播委托属性作为事件
    for (TFieldIterator<FMulticastDelegateProperty> DelegateIt(BlueprintClass, EFieldIteratorFlags::ExcludeSuper); DelegateIt; ++DelegateIt)
    {
        FMulticastDelegateProperty* DelegateProp = *DelegateIt;
        if (!DelegateProp)
        {
            continue;
        }

        TSharedPtr<FJsonObject> EventJson = MakeShareable(new FJsonObject());
        EventJson->SetStringField(TEXT("Name"), DelegateProp->GetName());
        EventJson->SetStringField(TEXT("EventType"), TEXT("MulticastDelegate"));

        // 收集委托签名参数
        EventJson->SetArrayField(TEXT("Parameters"), CollectFunctionParams(DelegateProp->SignatureFunction));
        EventsArray.Add(MakeShareable(new FJsonValueObject(EventJson)));
    }

    return EventsArray;
}

TArray<TSharedPtr<FJsonValue>> FUnLuaBlueprintExportHelper::CollectComponents(UBlueprint* Blueprint)
{
    TArray<TSharedPtr<FJsonValue>> ComponentsArray;

    if (!Blueprint)
    {
        return ComponentsArray;
    }

    // 从 SimpleConstructionScript 获取组件
    USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
    if (SCS)
    {
        const TArray<USCS_Node*>& AllNodes = SCS->GetAllNodes();
        for (USCS_Node* Node : AllNodes)
        {
            if (!Node)
            {
                continue;
            }

            TSharedPtr<FJsonObject> CompJson = MakeShareable(new FJsonObject());
            CompJson->SetStringField(TEXT("Name"), Node->GetVariableName().ToString());

            if (Node->ComponentClass)
            {
                CompJson->SetStringField(TEXT("Class"), GetClassDisplayName(Node->ComponentClass));
            }
            else
            {
                CompJson->SetStringField(TEXT("Class"), TEXT("Unknown"));
            }

            // 父组件信息
            if (Node->ParentComponentOrVariableName != NAME_None)
            {
                CompJson->SetStringField(TEXT("Parent"), Node->ParentComponentOrVariableName.ToString());
            }

            // 检查是否为根组件
            bool bIsRoot = (SCS->GetDefaultSceneRootNode() == Node);
            CompJson->SetBoolField(TEXT("IsRoot"), bIsRoot);

            ComponentsArray.Add(MakeShareable(new FJsonValueObject(CompJson)));
        }
    }

    return ComponentsArray;
}

bool FUnLuaBlueprintExportHelper::SaveResultToFile(const TSharedPtr<FJsonObject>& RootJson, const FString& OutputPath)
{
    // 确保输出目录存在
    IFileManager& FileManager = IFileManager::Get();
    FString Directory = FPaths::GetPath(OutputPath);
    if (!FileManager.DirectoryExists(*Directory))
    {
        FileManager.MakeDirectory(*Directory, true);
    }

    // 序列化为 JSON 字符串
    FString JsonString;
    TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&JsonString);
    FJsonSerializer::Serialize(RootJson.ToSharedRef(), Writer);

    // 保存到文件
    if (FFileHelper::SaveStringToFile(JsonString, *OutputPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    {
        UE_LOG(LogUnLuaBPExportHelper, Display, TEXT("Successfully saved to: %s"), *OutputPath);
        return true;
    }
    else
    {
        UE_LOG(LogUnLuaBPExportHelper, Error, TEXT("Failed to save to: %s"), *OutputPath);
        return false;
    }
}
