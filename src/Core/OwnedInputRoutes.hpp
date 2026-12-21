#pragma once

#include <cstddef>
#include <memory>
#include <vector>

// 子の入力で共有する型
class LaidOutCode;

namespace Core {
	// 子の構文とコメントを所有する型
	class SourceProjector;
	class SyntaxModel;
	class CommentRepository;

	// 投影へ渡す子の所有経路（取得権限は投影だけが持つ）
	class OwnedInputRoutes {
	private:

		friend class SourceProjector;

		// 子のコードとコメントの別々の所有物
		struct Child {
			size_t Ordinal; // 親ドキュメントの埋込の順
			std::shared_ptr<const SyntaxModel> Syntax; // 子の静的解析と観測だけへ渡す正規化後の構文
			std::shared_ptr<const LaidOutCode> Code; // 親の中核へ渡すコードだけの経路
			std::shared_ptr<const CommentRepository> Comments; // 子の配置と静的解析だけへ渡す所有記録
		};

		std::vector<Child> Children; // 最終テキストを持たない入力所有の並び

	public:

		void Add(
			std::shared_ptr<const SyntaxModel> Syntax,
			std::shared_ptr<const LaidOutCode> Code,
			std::shared_ptr<const CommentRepository> Comments,
			const size_t Ordinal
		); // 子の所有経路の受渡関数
	};
} // namespace Core
