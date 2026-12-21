#pragma once

#include <array>
#include <cstdint>

namespace Core::UnicodeCurrency {
	inline constexpr std::array<uint64_t, 17> Ranges {
		0X144000A5,
		0XB1E0058F,
		0XC160060B,
		0XFFC007FF,
		0X13E4009F3,
		0X13F6009FB,
		0X15E200AF1,
		0X17F200BF9,
		0X1C7E00E3F,
		0X2FB6017DB,
		0X4140020C0,
		0X150700A838,
		0X1FBF80FDFC,
		0X1FCD20FE69,
		0X23FBA11FE0,
		0X3C5FE1E2FF,
		0X3D9601ECB0
	};
}
