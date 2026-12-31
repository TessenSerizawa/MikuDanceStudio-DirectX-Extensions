#pragma once

namespace apn::dark
{
	//
	// このクラスはこのプログラムのバージョンを管理します。
	//
	inline struct version_info_t {
		//
		// プラグイン名とバージョン番号です。
		// ※移植元のmm_jd r5に、MikuDanceStudio版の番号を付けています。
		//
		const std::wstring name = L"ダークモード化";
		const std::wstring version = L"r5 (MikuDanceStudio 1)";
	} version_info;
}
