#include "Recording.h"

#include <gtest/gtest.h>
#include <string>

namespace {
std::string md5(const std::string& text) {
	return Recording::md5_hex(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}
} // namespace

TEST(Recording, Md5MatchesKnownValues) {
	EXPECT_EQ(md5(""), "d41d8cd98f00b204e9800998ecf8427e");
	EXPECT_EQ(md5("abc"), "900150983cd24fb0d6963f7d28e17f72");
	EXPECT_EQ(md5("The quick brown fox jumps over the lazy dog"), "9e107d9d372bb6826bd81d3542a419d6");
	// longer than a block, and exactly 64
	EXPECT_EQ(md5(std::string(64, 'a')), "014842d480b571495a4a0363793f7367");
	EXPECT_EQ(md5(std::string(1000, 'a')), "cabe45dcc9ae5b66ba86600cca6b8ba8");
}

#include "RecordingCompression.h"
#include <filesystem>
#include <fstream>
#include <random>
#include <zlib.h>

namespace {
using Bytes = RecordingCompression::Bytes;
void u32(Bytes& b, uint32_t n) { for (int i=0;i<4;++i) b.push_back(static_cast<uint8_t>(n>>(i*8))); }
void var(Bytes& b, uint64_t n) { RecordingCompression::put_number(b,n); }
struct RecordingFile {
    std::filesystem::path path = std::filesystem::temp_directory_path() / (std::string("openc1-recording-") + testing::UnitTest::GetInstance()->current_test_info()->name() + ".c1rec");
    std::ofstream out{path,std::ios::binary|std::ios::trunc};
    struct Entry { std::string type; uint32_t tick; uint64_t offset; };
    std::vector<Entry> entries;
    RecordingFile(uint32_t version=3) {
        out.write("C1REC\r\n\x1a",8); Bytes h; u32(h,version);u32(h,0);write(h);
    }
    ~RecordingFile() { out.close();std::filesystem::remove(path); }
    void write(const Bytes& b) { out.write(reinterpret_cast<const char*>(b.data()),static_cast<std::streamsize>(b.size())); }
    void chunk(std::string type,uint32_t tick,const Bytes& raw) {
        entries.push_back({type,tick,static_cast<uint64_t>(out.tellp())});
        Bytes packed(compressBound(raw.size()));uLongf size=packed.size();
        if(compress2(packed.data(),&size,raw.data(),raw.size(),6)!=Z_OK)throw std::runtime_error("compress");
        packed.resize(size);out.write(type.data(),4);Bytes h;u32(h,static_cast<uint32_t>(size));u32(h,static_cast<uint32_t>(raw.size()));u32(h,tick);write(h);write(packed);
    }
    void view(uint32_t tick) { chunk("VIEW",tick,{1,0,0,0,0}); } // one empty picture
    void finish(bool index=true) {
        if(index){
            const auto offset=static_cast<uint64_t>(out.tellp());Bytes b;var(b,entries.size());
            for(const auto& e:entries){b.insert(b.end(),e.type.begin(),e.type.end());var(b,e.tick);var(b,e.tick);var(b,e.offset);}
            chunk("INDX",0,b);out.write("C1RECEND",8);Bytes tail;for(int i=0;i<8;++i)tail.push_back(static_cast<uint8_t>(offset>>(i*8)));write(tail);
        }
        out.close();
    }
};
}

TEST(Recording, CheckpointPatchRoundTripsInsertDeleteAndRandomChanges) {
    std::mt19937 random(71);Bytes before(65536);for(auto& b:before)b=static_cast<uint8_t>(random());
    Bytes after=before;after.erase(after.begin()+123,after.begin()+234);after.insert(after.begin()+5000,317,42);
    for(int i=0;i<64;++i)after[random()%after.size()]=static_cast<uint8_t>(random());
    auto patch=RecordingCompression::delta(before,after);
    EXPECT_EQ(RecordingCompression::apply(before,patch),after);
    EXPECT_LT(patch.size(),after.size()/8);
    for(const auto& b:std::vector<Bytes>{{}, {1},Bytes(77,3)})
        for(const auto& a:std::vector<Bytes>{{},{2},Bytes(93,4)})
            EXPECT_EQ(RecordingCompression::apply(b,RecordingCompression::delta(b,a)),a);
}

TEST(Recording, RejectsCorruptCheckpointPatches) {
    for(const Bytes patch:std::vector<Bytes>{{128},{1,3,5},{2,0},{2,4,5},{0,2,1}})
        EXPECT_THROW(RecordingCompression::apply({},patch),std::runtime_error);
}

TEST(Recording, ReadsLegacyAndUnfinishedRecordings) {
    for(uint32_t version:{1u,2u})for(bool indexed:{false,true}){
        RecordingFile f(version);f.chunk("SNAP",10,{1,2,3});f.view(10);f.finish(indexed);
        Recording::Player p(f.path);EXPECT_EQ(p.first_tick(),10u);EXPECT_TRUE(p.items_at(10).empty());
        EXPECT_EQ(p.world_at(10),(Bytes{1,2,3}));
    }
}

TEST(Recording, ReconstructsCheckpointChainDuringBackwardSeeking) {
    RecordingFile f;Bytes before(4096,7),after=before;after[300]=29;
    f.chunk("SNAP",10,before);Bytes patch;u32(patch,10);auto delta=RecordingCompression::delta(before,after);patch.insert(patch.end(),delta.begin(),delta.end());
    f.chunk("DLTA",20,patch);f.view(10);f.view(20);f.finish();Recording::Player p(f.path);
    EXPECT_EQ(p.world_at(20),after);EXPECT_EQ(p.world_at(10),before);EXPECT_EQ(p.world_at(20),after);
}

TEST(Recording, StreamsIndexOffsetsBeyondFourGiB) {
    RecordingFile f(2);f.out.seekp((uint64_t{1}<<32)+1024);f.chunk("SNAP",10,{4,5,6});f.view(10);f.finish();
    Recording::Player p(f.path);EXPECT_EQ(p.world_at(10),(Bytes{4,5,6}));EXPECT_TRUE(p.items_at(10).empty());
}

#include "EngineContext.h"
#include "WorldState.h"
#include "PathManager.h"
#include "objects/Bubble.h"
#include "objects/ObjectManager.h"
#include "objects/SimpleObject.h"
#include "objects/Creature.h"
#include "common/backend/NullBackend.h"

TEST(Recording, CompactKeepsEventsBetweenVisualSamplesAndFullDetailRemainsAvailable) {
    const auto dir=std::filesystem::temp_directory_path()/"openc1-profile-regression";
    std::filesystem::create_directories(dir);
    for(bool compact:{false,true}){
        g_engine_context.reset();g_engine_context.paths->set_main_directory(dir);
        if(!get_backend())set_backend(NullBackend::get_instance());
        const auto path=dir/(compact ? "compact.c1rec" : "full.c1rec");
        Recording::start(path,compact);
        int pictures=0;
        for(uint32_t tick=0;tick<=8;++tick){
            g_engine_context.world->tick=tick;
            if(tick==1){
                auto* bubble=g_engine_context.objects->try_get(g_engine_context.objects->add<Bubble>())->as_bubble();bubble->text="Hello norn";
                auto* egg=g_engine_context.objects->try_get(g_engine_context.objects->add<SimpleObject>());egg->family=2;egg->genus=5;egg->species=2;
            }
            Recording::tick_events();
            if(Recording::begin_capture()){++pictures;Recording::end_capture();}
        }
        Recording::stop();Recording::Player player(path);
        EXPECT_EQ(pictures,compact ? 3 : 9);
        EXPECT_EQ(player.info().at("recording profile"),compact ? "Compact" : "Full detail");
        EXPECT_EQ(player.events().size(),3u);
        EXPECT_TRUE(std::any_of(player.events().begin(),player.events().end(),[](const auto& e){return e.kind==Recording::Event::SAID && e.tick==1 && e.text=="Someone: Hello norn";}));
        EXPECT_TRUE(std::any_of(player.events().begin(),player.events().end(),[](const auto& e){return e.kind==Recording::Event::EGG && e.tick==1;}));
    }
    g_engine_context.reset();std::filesystem::remove_all(dir);
}

#include "common/render/RenderSystem.h"
#include "ImageManager.h"
TEST(Recording, BubblePreservesMixedCaseAndDrawsBackdropWithLettersAboveScenery) {
    const auto dir=std::filesystem::temp_directory_path()/"openc1-bubble-regression";
    std::filesystem::create_directories(dir/"Images");
    Bytes font(9472,0);for(size_t i=0;i<128;++i)font[128*72+i*2]=6;font[128*72+'a'*2]=4;
    std::ofstream out(dir/"Images/charset.dta",std::ios::binary);out.write(reinterpret_cast<const char*>(font.data()),font.size());out.close();
    g_engine_context.reset();g_engine_context.paths->set_main_directory(dir);
    if(!get_backend())set_backend(NullBackend::get_instance());
    auto* bubble=g_engine_context.objects->try_get(g_engine_context.objects->add<Bubble>())->as_bubble();
    ImageGallery gallery;gallery.texture_locations={{0,0,156,20}};
    bubble->part=DullPart(gallery,0,10,20,-100);bubble->text="Aa";
    struct Target : NullRenderTarget {
        std::vector<float> widths;
        void renderTexture(const Texture&,Rect2i,Rect2f dest,RenderOptions) override { if(dest.x>=0 && dest.x<800)widths.push_back(dest.width); }
    } target;
    RenderSystem render;render.add(create_render_item_texture({},Rect2i{0,0,200,20},10,20,2000000000));
    bubble->render(render);render.draw({{0,0,800,600},8352,{0,0,800,600},&target});
    EXPECT_EQ(target.widths,(std::vector<float>{200,156,6,4}));
    g_engine_context.reset();std::filesystem::remove_all(dir);
}

TEST(Recording, OpensExistingLargeRecordingWithBoundedChunkReads) {
    const auto* input=std::getenv("OPENC1_RECORDING_TEST_INPUT");
    if(!input)GTEST_SKIP()<<"Optional read-only large recording check";
    Recording::Player player(input);
    EXPECT_LE(player.first_tick(),player.last_tick());
    for(const auto tick:{player.first_tick(),player.last_tick(),player.first_tick()+(player.last_tick()-player.first_tick())/2}) {
        EXPECT_FALSE(player.items_at(tick).empty());EXPECT_FALSE(player.creatures_at(tick).empty());
        auto world=player.world_at(tick);EXPECT_FALSE(world.empty());
    }
    std::cout<<"Large recording ticks "<<player.first_tick()<<"-"<<player.last_tick()<<", "<<player.events().size()<<" events\n";
}

#include "fileformats/sfc/CBiochemistry.h"
TEST(Recording, CompactPopulationRecordingIsSmallerWithIdenticalLifeEvents) {
    const auto dir=std::filesystem::temp_directory_path()/"openc1-recording-population";
    std::filesystem::create_directories(dir);
    uint64_t sizes[2]{};std::vector<Recording::Event> events[2];
    for(int profile=0;profile<2;++profile){
        g_engine_context.reset();g_engine_context.paths->set_main_directory(dir);
        Image image;image.width=image.height=1;image.format=if_rgb24;image.data=shared_array<uint8_t>(3);
        ImageGallery art;art.name="test";art.texture_locations={{0,0,1,1}};art.source=std::make_shared<MultiImage>(MultiImage{image});
        std::vector<Creature*> population;
        for(int i=0;i<100;++i){
            auto* c=g_engine_context.objects->try_get(g_engine_context.objects->add<Creature>())->as_creature();
            c->moniker=std::to_string(1000+i);c->genus=1;c->body=std::make_unique<Body>();c->biochemistry=std::make_shared<sfc::CBiochemistryV1>();population.push_back(c);
        }
        const auto path=dir/(profile ? "compact.c1rec" : "full.c1rec");Recording::start(path,profile==1);
        std::mt19937 random(891);
        for(uint32_t tick=0;tick<1024;++tick){
            g_engine_context.world->tick=tick;
            for(auto* c:population){
                ++c->age_ticks;
                for(auto& chemical:c->biochemistry->chemicals)chemical.concentration=static_cast<uint8_t>(random());
            }
            if(tick==17)population.front()->dead=1;
            Recording::tick_events();
            if(Recording::begin_capture()){
                for(size_t i=0;i<population.size();++i){Recording::set_owner(*population[i]);for(int part=0;part<8;++part)
                    Recording::note(art,0,static_cast<float>((tick+i)%700+part),static_cast<float>(i+part),part,part==0 && tick<100 ? 2 : 0);}
                Recording::end_capture();
            }
        }
        Recording::stop();sizes[profile]=std::filesystem::file_size(path);Recording::Player player(path);events[profile]=player.events();
        EXPECT_EQ(player.creatures_at(1000).size(),100u);
        std::vector<Recording::Item> interpolated;player.items_between(33.5,interpolated);EXPECT_EQ(interpolated.size(),800u);
        EXPECT_TRUE(std::any_of(interpolated.begin(),interpolated.end(),[](const auto& item){return item.layer==2;}));
        EXPECT_TRUE(std::all_of(player.items_at(120).begin(),player.items_at(120).end(),[](const auto& item){return item.layer==0;}));
        EXPECT_FALSE(player.world_at(0).empty());
        const auto converted=dir/(profile ? "compact-again.c1rec" : "converted.c1rec");
        const auto stats=Recording::convert_copy(path,converted);
        Recording::Player copy(converted);
        EXPECT_EQ(copy.first_tick(),player.first_tick());EXPECT_EQ(copy.last_tick(),player.last_tick());
        EXPECT_EQ(stats.events,player.events().size());EXPECT_EQ(copy.world_at(0),player.world_at(0));
        for(uint32_t requested:{0u,17u,100u,511u,1023u}) {
            const auto tick=copy.shown_tick(requested);
            const auto& a=player.items_at(tick);const auto& b=copy.items_at(tick);
            ASSERT_EQ(a.size(),b.size());
            for(size_t i=0;i<a.size();++i) {
                EXPECT_EQ(a[i].owner,b[i].owner);EXPECT_EQ(a[i].part,b[i].part);EXPECT_EQ(a[i].asset,b[i].asset);
                EXPECT_EQ(a[i].frame,b[i].frame);EXPECT_EQ(a[i].layer,b[i].layer);EXPECT_EQ(a[i].z,b[i].z);
                EXPECT_EQ(a[i].x,b[i].x);EXPECT_EQ(a[i].y,b[i].y);
            }
        }
        EXPECT_EQ(copy.creatures_at(0).front().chemicals,player.creatures_at(0).front().chemicals);
        const auto fullcopy=dir/(profile ? "full-copy-of-compact.c1rec" : "full-copy.c1rec");
        const auto lossless=Recording::convert_copy(path,fullcopy,false);
        EXPECT_EQ(Recording::Player(fullcopy).last_tick(),player.last_tick());
        EXPECT_GE(lossless.pictures,stats.pictures);
    }
    ASSERT_EQ(events[0].size(),events[1].size());
    for(size_t i=0;i<events[0].size();++i){EXPECT_EQ(events[0][i].tick,events[1][i].tick);EXPECT_EQ(events[0][i].text,events[1][i].text);}
    EXPECT_LT(sizes[1],sizes[0]/2);
    std::cout<<"100 Norns / 1,024 ticks: full="<<sizes[0]<<" compact="<<sizes[1]<<" bytes; identical events\n";
    g_engine_context.reset();std::filesystem::remove_all(dir);
}

#include "SFCSerialization.h"
#include "common/io/VectorWriter.h"
#include "fileformats/sfc/SFCFile.h"
TEST(Recording, WriterCheckpointPatchesRestoreExactSavedWorldsInBothProfiles) {
    const auto dir=std::filesystem::temp_directory_path()/"openc1-recording-checkpoints";
    std::filesystem::create_directories(dir);
    for(bool compact:{false,true}){
        g_engine_context.reset();g_engine_context.paths->set_main_directory(dir);
        const uint32_t interval=compact ? 18000 : 3000;
        const auto path=dir/(compact ? "compact.c1rec" : "full.c1rec");
        Recording::start(path,compact);
        std::vector<Bytes> expected;
        for(uint32_t tick:{0u,interval,interval*2}){
            g_engine_context.world->tick=tick;
            if(Recording::begin_capture())Recording::end_capture();
            VectorWriter writer;auto sfc=sfc_dump_everything();sfc::write_sfc_v1_file(writer,sfc);expected.push_back(writer.vector());
        }
        Recording::stop();Recording::Player player(path);
        EXPECT_EQ(player.world_at(interval*2),expected[2]);EXPECT_EQ(player.world_at(0),expected[0]);EXPECT_EQ(player.world_at(interval),expected[1]);
        std::ifstream in(path,std::ios::binary);in.seekg(16);int patches=0;
        while(in){char h[16];in.read(h,16);if(in.gcount()!=16 || std::string(h,8)=="C1RECEND")break;
            uint32_t stored=0;for(int i=0;i<4;++i)stored|=uint32_t(static_cast<uint8_t>(h[4+i]))<<(i*8);
            patches+=std::string(h,4)=="DLTA";in.seekg(stored,std::ios::cur);
        }
        EXPECT_EQ(patches,2);
        const auto converted=dir/(compact ? "converted-compact.c1rec" : "converted-full.c1rec");
        const auto stats=Recording::convert_copy(path,converted,false);
        EXPECT_EQ(stats.checkpoints,3u);Recording::Player copy(converted);
        EXPECT_EQ(copy.world_at(interval*2),expected[2]);EXPECT_EQ(copy.world_at(0),expected[0]);EXPECT_EQ(copy.world_at(interval),expected[1]);
    }
    g_engine_context.reset();std::filesystem::remove_all(dir);
}

TEST(Recording, ConverterUpgradesLegacyAndUnfinishedWithoutChangingSource) {
    for(uint32_t version:{1u,2u})for(bool indexed:{false,true}) {
        RecordingFile source(version);source.chunk("SNAP",10,{1,2,3});source.view(10);source.view(11);source.finish(indexed);
        const auto before=std::filesystem::file_size(source.path);
        auto output=source.path;output+=".compact.c1rec";std::filesystem::remove(output);
        const auto stats=Recording::convert_copy(source.path,output);
        EXPECT_EQ(std::filesystem::file_size(source.path),before);EXPECT_EQ(stats.pictures,2u);
        { Recording::Player copy(output);EXPECT_EQ(copy.first_tick(),10u);EXPECT_EQ(copy.last_tick(),11u);EXPECT_EQ(copy.world_at(11),(Bytes{1,2,3})); } // closed before removing (Windows)
        EXPECT_THROW(Recording::convert_copy(source.path,output),std::exception);
        EXPECT_THROW(Recording::convert_copy(source.path,source.path),std::exception);
        std::filesystem::remove(output);
    }
}

TEST(Recording, ConverterRejectsCorruptionAndNeverPublishesPartialOutput) {
    RecordingFile source;source.view(10);source.chunk("????",10,{1,2,3});source.finish();
    auto output=source.path;output+=".compact.c1rec";
    EXPECT_THROW(Recording::convert_copy(source.path,output),std::exception);EXPECT_FALSE(std::filesystem::exists(output));
    for(const auto& entry:std::filesystem::directory_iterator(source.path.parent_path()))
        EXPECT_NE(entry.path().filename().string().find(output.filename().string()+".converting-"),0u);
}

TEST(Recording, ConverterPreservesEmbeddedLegacySpritePixels) {
    for(uint32_t version:{1u,2u}) {
        RecordingFile source(version);Bytes asset;var(asset,0);var(asset,3);asset.insert(asset.end(),{'a','r','t'});
        if(version>=2)asset.push_back(0); // embedded pixels
        var(asset,0);asset.push_back(0);var(asset,0);var(asset,1);
        var(asset,1);var(asset,1);asset.push_back(static_cast<uint8_t>(if_rgb24));
        asset.insert(asset.end(),{21,42,63,0,0,0,0});
        source.chunk("ASET",10,asset);source.view(10);source.finish();
        auto output=source.path;output+=".compact.c1rec";std::filesystem::remove(output);
        Recording::convert_copy(source.path,output);
        { // the player is closed before the file is removed (Windows)
            Recording::Player copy(output);
            ASSERT_EQ(copy.assets().size(),1u);ASSERT_EQ(copy.assets()[0].images.size(),1u);
            EXPECT_EQ(copy.assets()[0].images[0].data[0],21);EXPECT_EQ(copy.assets()[0].images[0].data[2],63);
        }
        std::filesystem::remove(output);
    }
}

#ifndef _WIN32
#include "common/io/FileWriteFailureTest.h"
TEST(Recording, ConverterWriteFailureDoesNotPublishOrChangeInput) {
    RecordingFile source;source.view(10);source.finish();
    const auto before=std::filesystem::file_size(source.path);auto output=source.path;output+=".compact.c1rec";
    {
        FileWriteFailure failure;if(!failure)GTEST_SKIP()<<"Unable to set file-size limit";
        EXPECT_THROW(Recording::convert_copy(source.path,output),std::exception);
    }
    EXPECT_FALSE(std::filesystem::exists(output));EXPECT_EQ(std::filesystem::file_size(source.path),before);
}
#endif

TEST(Recording, ConverterCannotOverwriteOutputCreatedDuringConversion) {
    RecordingFile source;source.view(10);source.finish();auto output=source.path;output+=".compact.c1rec";
    bool created=false;
    EXPECT_THROW(Recording::convert_copy(source.path,output,true,[&](uint64_t,uint64_t){
        if(!created){std::ofstream(output)<<"keep this file";created=true;}
    }),std::exception);
    std::ifstream in(output);std::string text;std::getline(in,text);EXPECT_EQ(text,"keep this file");
    in.close();std::filesystem::remove(output);
}

TEST(Recording, ConverterRejectsSourceChangedDuringConversion) {
    RecordingFile source;source.view(10);source.finish();auto output=source.path;output+=".compact.c1rec";
    bool changed=false;
    EXPECT_THROW(Recording::convert_copy(source.path,output,true,[&](uint64_t,uint64_t){
        if(!changed){std::ofstream(source.path,std::ios::binary|std::ios::app).put('x');changed=true;}
    }),std::exception);
    EXPECT_FALSE(std::filesystem::exists(output));
}
