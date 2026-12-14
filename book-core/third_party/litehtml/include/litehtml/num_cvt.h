#ifndef NUM_CVT_H
#define NUM_CVT_H

#include "types.h"

namespace litehtml
{
	namespace num_cvt
	{
		string to_latin_lower(int val);
		string to_latin_upper(int val);
		string to_greek_lower(int val);
		string to_roman_lower(int value);
		string to_roman_upper(int value);
		string to_cjk_ideographic(int value);
		string to_armenian(int value);
		string to_georgian(int value);
		string to_hebrew(int value);
		string to_hiragana(int value);
		string to_hiragana_iroha(int value);
		string to_katakana(int value);
		string to_katakana_iroha(int value);
	}
}

#endif	// NUM_CVT_H
