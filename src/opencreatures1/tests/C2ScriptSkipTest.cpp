#include "C2Scripts.h"

#include <gtest/gtest.h>

// C2-FIX-157, C2-FIX-165, C2-FIX-275: the interpreter skips by whole commands

namespace {

std::string after(const std::string& text, size_t at) {
	return text.substr(at);
}

} // namespace

TEST(C2ScriptSkip, FalseDoifSkipsToItsEndiCountingNesting) {
	const std::string t = "doif var4 eq 7,doif var5 eq 7,setv var6 8,endi,setv var6 9,endi,setv var3 3,endm";
	// called with the position just after the condition, as the command does
	const auto from = t.find("doif var5");
	EXPECT_EQ(after(t, C2Scripts::skip_block_text(t, from, true)), "setv var3 3,endm");
}

TEST(C2ScriptSkip, ElseOfTheSameLevelStopsTheSkip) {
	// a false doif whose else follows
	const std::string body = "setv var6 8,else,setv var6 9,endi,endm";
	EXPECT_EQ(after(body, C2Scripts::skip_block_text(body, 0, true)), "setv var6 9,endi,endm");
	// after a true branch, the else is skipped to its endi
	EXPECT_EQ(after(body, C2Scripts::skip_block_text(body, 0, false)), "endm");
}

TEST(C2ScriptSkip, LettersInBracketsAreNotWords) {
	const std::string t = "say$ [do it else where endi],setv var0 1,endi,endm";
	EXPECT_EQ(after(t, C2Scripts::skip_block_text(t, 0, true)), "endm");
}

TEST(C2ScriptSkip, NamesAfterCommandsAreNotWords) {
	const std::string t = "snde else,new: simp endi 1 0 100 0,gsub doif,endi,endm";
	EXPECT_EQ(after(t, C2Scripts::skip_block_text(t, 0, true)), "endm");
}

TEST(C2ScriptSkip, NoMatchingEndiGoesToTheEnd) {
	const std::string t = "setv var0 1,endm";
	EXPECT_EQ(C2Scripts::skip_block_text(t, 0, true), t.size());
}

TEST(C2ScriptSkip, EmptyEnumerationSkipsItsOwnNext) {
	// the outer enumeration's arguments are read; its body holds a nested one
	const std::string body = "enum 1 2 4,setv var0 1,next,setv var0 2,next,setv var9 9,endm";
	EXPECT_EQ(after(body, C2Scripts::skip_enum_text(body, 0)), "setv var9 9,endm");
}

TEST(C2ScriptSkip, UnmatchedEnumerationEndsTheText) {
	// the inner enumeration takes the only next; the outer has none, so the text is used up
	const std::string body = "enum 1 2 4,setv var0 1,next,endm";
	EXPECT_EQ(C2Scripts::skip_enum_text(body, 0), body.size());
	const std::string no_next = "setv var0 1,endm";
	EXPECT_EQ(C2Scripts::skip_enum_text(no_next, 0), no_next.size());
}

TEST(C2ScriptSkip, GsubLabelOnlyInCommandPosition) {
	const std::string t = "say$ [subr abcd],gsub abcd,stop,subr abcd,setv var0 1,retn,endm";
	const auto at = C2Scripts::find_subr_text(t, "abcd");
	ASSERT_NE(at, std::string::npos);
	EXPECT_EQ(after(t, at), "setv var0 1,retn,endm");
	EXPECT_EQ(C2Scripts::find_subr_text("say$ [subr abcd],endm", "abcd"), std::string::npos);
}
