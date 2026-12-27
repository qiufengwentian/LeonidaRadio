#include "runtime/supported_resource_identity.hpp"

namespace leonidaradio::runtime {

std::map<std::string, resources::ExpectedIdentity>
supported_v142_expected_identities() {
    using resources::ExpectedIdentity;
    return {
        {"music", ExpectedIdentity{
            "music",
            "9b01fa1d9e953562a1a4ae23781e4aef63c2fef4512b3164ccfd41fd130b7821"}},
        {"npc", ExpectedIdentity{
            "npc",
            "b3b6ed3954e3468a8e6184146488c3f056aecf55449cd9a16cf178ec9823e6f8"}},
        {"police_unified", ExpectedIdentity{
            "police_unified",
            "c9c53ff4116304484ac0b9423e689e4d6f33e620f801a46ae5db6e66f5bf2d25"}},
        {"radio", ExpectedIdentity{
            "radio",
            "e7501f3622d07935732d6fb06067d975eab410ca4851ff2672329b38d91024e7"}},
    };
}

}  // namespace leonidaradio::runtime
