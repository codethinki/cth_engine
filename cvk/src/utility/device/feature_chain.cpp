#include "cvk/utility/device/feature_chain.hpp"

#include <algorithm>
#include <ranges>
#include <utility>


namespace cvk::dev {
using std::span;

FeatureChain::FeatureChain(span<std::string const> extensions) :
    _structs{
        []<class... Ts>(std::type_identity<std::tuple<Ts...>>) {
            return feature_structs_t{Ts{.sType = feature_struct<Ts>::TYPE, .pNext = nullptr}...};
        }(std::type_identity<feature_structs_t>{})
    } {
    [&]<size_t... Is>(std::index_sequence<Is...>) {
        ((_linked[Is] = [&] {
            constexpr auto name = feature_struct<std::tuple_element_t<Is,
                feature_structs_t>>::EXTENSION;
            return name.empty() || std::ranges::contains(extensions, name);
        }()), ...);
    }(std::make_index_sequence<FEATURE_STRUCTS>{});

    link();
}

FeatureChain::FeatureChain(DeviceFeatures const& features, span<std::string const> extensions) :
    FeatureChain{extensions} {
    auto const bits = features.bits();

    std::apply(
        [&]<class... Ts>(Ts&... structs) {
            ([&] {
                for(auto const [index, flag] : std::views::enumerate(flags(structs)))
                    flag = bits[feature_offset<Ts> + static_cast<size_t>(index)]
                        ? VK_TRUE
                        : VK_FALSE;
            }(), ...);
        },
        _structs
    );
}

DeviceFeatures FeatureChain::features() const {
    auto bits = DeviceFeatures{}.bits();

    std::apply(
        [&]<class... Ts>(Ts const&... structs) {
            ([&] {
                for(auto const [index, flag] : std::views::enumerate(flags(structs)))
                    bits[feature_offset<Ts> + static_cast<size_t>(index)] = flag == VK_TRUE;
            }(), ...);
        },
        _structs
    );

    return DeviceFeatures::FromBits(bits);
}

void FeatureChain::link() {
    void* next = nullptr;

    // back to front: each linked struct points to the next linked one
    [&]<size_t... Is>(std::index_sequence<Is...>) {
        ([&] {
            constexpr size_t index = FEATURE_STRUCTS - 1 - Is;
            auto& features = std::get<index>(_structs);

            features.pNext = _linked[index] ? next : nullptr;
            if(_linked[index])
                next = &features;
        }(), ...);
    }(std::make_index_sequence<FEATURE_STRUCTS>{});
}

DeviceFeatures query_features(
    vk_not_null<VkPhysicalDevice> vkDevice,
    span<std::string const> extensions
) {
    FeatureChain chain{extensions};
    vkGetPhysicalDeviceFeatures2(vkDevice.get(), chain.get());
    return chain.features();
}
}
