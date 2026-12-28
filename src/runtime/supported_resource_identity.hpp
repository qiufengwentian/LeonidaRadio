#pragma once

#include "leonidaradio/resources/subtitle_pack.hpp"

#include <map>
#include <string>

namespace leonidaradio::runtime {

// 独立的最小内置 supported profile：四项 audio_revision 全部抄自固定官方
// v1.4.2 index.json（SHA-256
// 408958f4f9f8945d91608278428fa3662b774b8689a1c6d1f72a28374acb0bfb，
// release_tag=v1.4.2，repository=liusihang/GTAVI-LocalizationPlus-Translations），
// 不从待验证 SQLite meta 反填。它只是资源身份白名单，不代表游戏实时播放身份已实机验证。
[[nodiscard]] std::map<std::string, resources::ExpectedIdentity>
supported_v142_expected_identities();

}  // namespace leonidaradio::runtime
