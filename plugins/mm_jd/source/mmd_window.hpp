#pragma once

namespace apn::dark
{
	//
	// このクラスはMikuDanceStudioのメインウィンドウを管理します。
	//
	inline struct mmd_window_t
	{
		//
		// メニューバーの状態です。項目が増減したことを調べるために使用されます。
		//
		int menu_item_count = 0;
		RECT last_item_rc = {};

		//
		// 初期化処理を実行します。
		//
		BOOL init()
		{
			MY_TRACE_FUNC("");

			return hive.slimbar.subclass(hive.theme_window);
		}

		//
		// 後始末処理を実行します。
		//
		BOOL exit()
		{
			MY_TRACE_FUNC("");

			return hive.slimbar.unsubclass();
		}

		//
		// パネルとコントロールの配置と描画をやり直します。
		//
		void update_layout()
		{
			if (::IsIconic(hive.theme_window)) return;

			auto rc = RECT {};
			::GetClientRect(hive.theme_window, &rc);
			::SendMessage(hive.theme_window, WM_SIZE,
				::IsZoomed(hive.theme_window) ? SIZE_MAXIMIZED : SIZE_RESTORED,
				MAKELPARAM(rc.right, rc.bottom));
		}

		//
		// メニューバーの項目が変更された場合はスリムバーのレイアウトを更新します。
		// ※シーンの追加やプラグインの再検索でメニューバーの項目が増減します。
		//
		void check_menu()
		{
			if (!hive.slimbar.config.flag_use || !::IsWindow(hive.theme_window)) return;

			auto menu = ::GetMenu(hive.theme_window);
			auto c = ::GetMenuItemCount(menu);
			auto rc = RECT {};
			if (c > 0) ::GetMenuItemRect(hive.theme_window, menu, c - 1, &rc);

			// ウィンドウの移動は無視します。
			auto window_rc = my::get_window_rect(hive.theme_window);
			::OffsetRect(&rc, -window_rc.left, -window_rc.top);

			if (c == menu_item_count && ::EqualRect(&rc, &last_item_rc)) return;

			menu_item_count = c;
			last_item_rc = rc;

			hive.slimbar.update_layout();
		}
	} mmd_window;
}
