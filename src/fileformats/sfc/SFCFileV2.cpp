#include "SFCFileV2.h"

#include "MFCReader.h"
#include "MFCWriter.h"
#include "common/Exception.h"
#include "common/io/FileReader.h"
#include "common/io/FileWriter.h"

#include <fmt/core.h>

namespace sfc {

std::string CGalleryV2::filename() const {
	std::string name(filename_bytes.begin(), filename_bytes.end());
	auto end = name.find_last_not_of(std::string(" \0", 2));
	return end == std::string::npos ? std::string() : name.substr(0, end + 1);
}

std::string EntityV2::animation_string() const {
	if (!has_animation) {
		return {};
	}
	std::string s(animation_bytes.begin(), animation_bytes.end());
	auto nul = s.find('\0');
	return nul == std::string::npos ? s : s.substr(0, nul);
}

// The class tags and schema numbers of C2-SFC-001.
template <typename Archive>
static void register_v2_classes(Archive& ar) {
	ar.template register_class<MapDataV2>("MapData", 2);
	ar.template register_class<CGalleryV2>("CGallery", 2);
	ar.template register_class<CRoomV2>("CRoom", 1);
	ar.template register_class<CDoorV2>("CDoor", 1);
	ar.template register_class<EntityV2>("Entity", 1);
	ar.template register_class<SimpleObjectV2>("SimpleObject", 2);
	ar.template register_class<PointerToolV2>("PointerTool", 2);
	ar.template register_class<CallButtonV2>("CallButton", 2);
	ar.template register_class<CompoundObjectV2>("CompoundObject", 2);
	ar.template register_class<VehicleV2>("Vehicle", 2);
	ar.template register_class<LiftV2>("Lift", 2);
	ar.template register_class<BlackboardV2>("Blackboard", 2);
	ar.template register_class<SceneryV2>("Scenery", 2);
	ar.template register_class<MacroV2>("Macro", 2);
}

SFCFileV2 read_sfc_v2_file(const std::filesystem::path& path) {
	FileReader in(path);
	return read_sfc_v2_file(in);
}

SFCFileV2 read_sfc_v2_file(Reader& in) {
	MFCReader reader(in);
	register_v2_classes(reader);
	SFCFileV2 sfc;
	sfc.serialize(reader);
	if (in.has_data_left()) {
		throw Exception(fmt::format("Creatures 2 world has unexpected data after byte {}", in.tell()));
	}
	return sfc;
}

void write_sfc_v2_file(const std::filesystem::path& path, SFCFileV2& sfc) {
	FileWriter out(path);
	write_sfc_v2_file(out, sfc);
	out.close();
}

void write_sfc_v2_file(Writer& out, SFCFileV2& sfc) {
	MFCWriter writer(out);
	register_v2_classes(writer);
	sfc.serialize(writer);
}

} // namespace sfc
