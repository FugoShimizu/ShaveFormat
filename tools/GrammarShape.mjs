import * as FileSystem from "node:fs";
import Path from "node:path";

/**
 * 編集する文法の型・名前・メンバーの位置を，変更前の形と照合する
 * 照合する定義の大きさ N に対して O(N)
 * @param {unknown} Actual 元の文法又は其の一部
 * @param {unknown} Expected 編集が前提とする形
 * @param {string} Location 不一致を報告する文法内のパス
 * @throws {Error} 型・名前・値又はメンバー数が前提と異なる場合
 */
export function AssertGrammarShape(Actual, Expected, Location) {
	// 文法の構造と値の照合
	if(Expected !== null && typeof Expected === "object") {
		if(Actual === null || typeof Actual !== "object" || Array.isArray(Actual) !== Array.isArray(Expected)) {
			throw new Error(`Grammar shape mismatch at ${Location}: expected an object of the same kind`);
		}
		if(Array.isArray(Expected) && Actual.length != Expected.length) {
			throw new Error(`Grammar shape mismatch at ${Location}: expected ${Expected.length} members, got ${Actual.length}`);
		}
		for(const [Key, Value] of Object.entries(Expected)) AssertGrammarShape(Actual[Key], Value, `${Location}.${Key}`);
	} else if(Actual !== Expected) throw new Error(`Grammar shape mismatch at ${Location}: expected ${Expected}, got ${Actual}`);
	// 終了
	return;
}

/**
 * 外部スキャナーが相対パスで取り込む共用ヘッダーを編集して埋め込み，生成先へコピーしたスキャナーを其のパスに依存させない
 * スキャナーと共用ヘッダーの長さ L・２つの編集の数の和 E に対して O(L E)
 * @param {string} Src 元の文法の `grammar.json` のパス
 * @param {Array<[string, string]>} Edits 共用ヘッダーへ適用する置換前と置換後の組の並び
 * @param {Array<[string, string]>} WrapperEdits 共用ヘッダーを取り込むスキャナーへ適用する置換前と置換後の組の並び
 * @return {string|undefined} 共用ヘッダーを埋め込んだスキャナー，外部スキャナーが無い文法は `undefined`
 * @throws {Error} 取込の行又は置換前の文字列が１つでない場合
 */
export function ReadSharedScanner(Src, Edits, WrapperEdits = []) {
	// 生成先へコピーする外部スキャナーのパス
	const ScannerSrc = Path.join(Path.dirname(Src), "scanner.c");
	// 外部スキャナーが無い文法の返戻
	if(!FileSystem.existsSync(ScannerSrc)) return undefined;
	// 共用ヘッダーの読込
	const Wrapper = FileSystem.readFileSync(ScannerSrc, "UTF-8"), Include = "#include \"../../common/scanner.h\"";
	const Header = FileSystem.readFileSync(Path.resolve(Path.dirname(Src), "../../common/scanner.h"), "UTF-8");
	// 上流の分岐が変われば，未確認のスキャナーを出力しない
	if(Wrapper.split(Include).length != 2) throw new Error("Grammar shape mismatch at scanner include");
	const [ExtendedHeader, ExtendedWrapper] = [[Header, Edits], [Wrapper, WrapperEdits]].map(
		([Text, Pairs]) => {
			for(const [Before] of Pairs) if(Text.split(Before).length != 2) {
				throw new Error("Grammar shape mismatch at scanner boundary: " + Before);
			}
			// 全ての編集を順に適用した本文の返戻
			return Pairs.reduce((Current, [Before, After]) => Current.replace(Before, () => After), Text);
		}
	);
	// 共用ヘッダーを含むスキャナーの返戻
	return ExtendedWrapper.replace(Include, () => ExtendedHeader.trimEnd());
}
