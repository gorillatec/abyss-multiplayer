#pragma once
#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "MotionCommandlet.generated.h"
UCLASS()
class UMotionCommandlet : public UCommandlet {
    GENERATED_BODY()
public:
    virtual int32 Main(const FString& Params) override;
};
