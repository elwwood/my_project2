# Digital Human API（数字人接口插件）

给数字人实现方的最小依赖：**接口 + 事件分发器 + 不依赖后端的自测器**。

这个插件**不包含**任何后端逻辑，也没有美术资源。它只定义"数字人要接收什么"，让数字人可以在
自己的工程里独立开发、编译、自测；最后把实现好的 Actor 合进主工程即可。

## 安装

1. 把整个 `DigitalHumanAPI` 文件夹拷到你工程的 `Plugins/` 下：

```
你的工程/
├── Content/
├── Plugins/
│   └── DigitalHumanAPI/
│       ├── DigitalHumanAPI.uplugin
│       └── Source/
└── 你的工程.uproject
```

2. 重新生成工程文件（右键 `.uproject` → Generate Visual Studio project files）。
3. 编译你的 Editor 目标。
4. 打开编辑器，如果插件没自动启用：Edit → Plugins → 搜 `Digital Human API` → 勾选 → 重启。

引擎版本：Unreal Engine 5.6（`EngineAssociation` 5.6）。

## 自测（不需要后端）

Play 后打开控制台：

```
DigitalHuman.TestSpeech 你好，我是数字人    # 一轮完整回复: Thinking → Speaking → Idle
DigitalHuman.TestInterrupt                  # 打断当前测试语音
DigitalHuman.TestEmotion sad 0.9            # 用户情绪上报
DigitalHuman.TestFailure                    # 一轮失败
```

命令会广播给世界里**所有实现 `IDigitalHumanAvatarInterface` 的 Actor**。
如果你的数字人收不到，先检查它是不是 Actor 类实现了接口（组件实现收不到）。

## 在你的模块里依赖它

`Build.cs`：

```csharp
PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });
PrivateDependencyModuleNames.AddRange(new string[] { "DigitalHumanAPI" });
```

头文件：

```cpp
#include "DigitalHumanAvatarInterface.h"   // 接口 + FDigitalHumanSpeech / FDigitalHumanAsset / EDigitalHumanState
#include "DigitalHumanDispatcher.h"        // 想自己广播事件时用（一般不需要）
```

## 最小的数字人 Actor

```cpp
UCLASS()
class AMyDigitalHuman : public AActor, public IDigitalHumanAvatarInterface
{
	GENERATED_BODY()
public:
	virtual void OnSpeechStarted_Implementation(const FDigitalHumanSpeech& Speech) override;
	virtual void OnSpeechFinished_Implementation(const FString& RequestId) override;
	virtual void OnSpeechInterrupted_Implementation(const FString& RequestId) override;
	FString SpeakingRequestId;
};

void AMyDigitalHuman::OnSpeechStarted_Implementation(const FDigitalHumanSpeech& Speech)
{
	SpeakingRequestId = Speech.RequestId;
	// 起口型/动作；Speech.bAudioPlayedBySubsystem == false 时自己播音频
}

void AMyDigitalHuman::OnSpeechFinished_Implementation(const FString& RequestId)
{
	if (RequestId != SpeakingRequestId) { return; }
	SpeakingRequestId.Empty();
	// 停口型
}

void AMyDigitalHuman::OnSpeechInterrupted_Implementation(const FString& RequestId)
{
	if (RequestId != SpeakingRequestId) { return; }  // 过滤旧轮
	SpeakingRequestId.Empty();
	// 立即停
}
```

完整的事件说明、音频两种模式、口型/资产接入、排错与验收清单见《数字人对接文档.md》。

## 合回主工程

1. 先把你的实现交付给主工程：C++ 文件（`.h/.cpp`）、或蓝图资产、或你的整个模块；
2. **主工程已经启用本插件，你不需要在那边再装一次**；但你的代码要保留
   `Build.cs` 里的 `"DigitalHumanAPI"` 依赖（如果文件并进主模块，主模块已有这个依赖，可删掉自己的）；
3. 蓝图里引用的接口类路径是 `/Script/DigitalHumanAPI.DigitalHumanAvatarInterface`，
   在主工程里完全一致，直接能加载；
4. 在 `EmotionAI` 关卡里删掉占位人 `DigitalHuman_Placeholder`，放上你的数字人。

### 版本一致（重要）

- 两边必须用**同一份**插件（同一个 zip）。插件版本不一致时，接口函数签名可能对不上，
  编译报 `does not override any member functions` 或者链接失败。
- **不要修改本插件的源码**。需要加事件 / 加字段，找 API 侧要新版，两边一起换。在插件里加自定义逻辑
  请写在你自己的模块里。
