import {
	ForDisplay,
	MaxInputBytes,
	type ProcessResult,
	QueuedRequestCause,
	QueuedRequestRemedy,
	RunFormatter
} from "./FormatterProcess";

import * as Vscode from "vscode";
import * as FileSystem from "fs";
import * as Path from "path";

// 整形処理の既定値と制御文字
const DefaultMaxChars: number = 128; // 既定の最大行幅
const DiagnosticMax: number = 1000; // 診断件数上限
const DiagnosticWaitMs: number = 5000; // 編集適用待機の上限５秒
const ResourceErrorCodes: Set<string> = new Set(["EAGAIN", "EMFILE", "ENFILE", "ENOMEM"]); // 一時的な起動リソースの不足

// リソース不足と入力上限の対処文
const ResourceRemedy: string =
"Retry after releasing memory or execution resources; report persistent failures with the formatter version.";

const SizeLimitRemedy: string = `Provide independently valid input within ${MaxInputBytes / 0X100000} MiB.`;

// 見送の直後では `; ` の前を原因，後を対処として示す解析の付加診断の固定文
const ParseNotices: Set<string> = new Set<string>(
	["input syntax error; correct the input syntax before retrying", "parser recognition failed; verify the source syntax"]
);

// `--lang` へ直接渡す `shavefmt` 対応 VS Code 言語識別子
const SupportedLangIds: string[] = [
	"c",
	"cpp",
	"csharp",
	"java",
	"go",
	"rust",
	"kotlin",
	"swift",
	"php",
	"javascript",
	"javascriptreact",
	"typescript",
	"typescriptreact",
	"ruby",
	"python",
	"json",
	"jsonc",
	"html",
	"css",
	"scss"
];

// 通知済ドキュメントの URI 集合
const NotifiedSessionReasons: Set<string> = new Set<string>(); // セッション内の通知済の理由
const NotifiedSettings: Set<string> = new Set<string>(); // 通知済の設定名
const NotifiedReasons: Map<string, Set<string>> = new Map<string, Set<string>>(); // ドキュメント毎の通知済の理由

// 通知と出力パネルの操作の型
type OutputLog = Pick<Vscode.OutputChannel, "appendLine"|"show">&{ Name: string|undefined }; // ドキュメント別の記録と表示（起動時の名前は未指定）
type NotificationAction = { Title: string, Run: () => Thenable<unknown> }; // 通知から実行する対処
// 整形編集の適用を待つドキュメント毎の診断更新
type PendingDiagnostics = { Watcher: Vscode.Disposable, Timer: ReturnType<typeof setTimeout> }; // 診断の反映待機

const PendingDiagnostics: Map<string, PendingDiagnostics> = new Map<string, PendingDiagnostics>();

// 規約警告の位置と文面
type LintRecord = { Row: number, Col: number, Msg: string, IsNotice: boolean, IsSkip: boolean, IsLocated: boolean }; // `IsNotice` は対処文，`IsSkip` は見送，`IsLocated` は原文の位置を持つ記録
type SkipReason = { Cause: string, Remedy: string|undefined, IsLocated: boolean }; // 見送の原因・直後の対処と位置付の見送の有無（対処が無ければ未指定）
type ParsedDiagnostics = { Diagnostics: Vscode.Diagnostic[], Skip: SkipReason|undefined }; // 診断と最初の見送（見送が無ければ未指定）

type FailureReason = {
	Cause: string,
	Remedy: string|undefined, // 対処が無ければ未指定
	Scope: "document"|"session"|"transient", // `document` は診断を残し，`session` は全体で重複の通知を抑え，`transient` はドキュメント毎の通知だけ
	CanReport: boolean,
	IsInstallation: boolean
}; // 原因と対処及び診断・通知・報告・導入の区分

// 保存すると本文が変わる為に整形しない理由（整形仕様 11.3 の対処の表に該当する対処が無い）
const UnrepresentableText: FailureReason = {
	Cause: "the document encoding cannot represent some characters",
	Remedy: undefined,
	Scope: "document",
	CanReport: false,
	IsInstallation: false
};

// VS Code がバイナリーと見做す為に整形しない理由（同上）
const BinaryText: FailureReason = {
	Cause: "VS Code reads text with NUL characters as binary",
	Remedy: undefined,
	Scope: "document",
	CanReport: false,
	IsInstallation: false
};

// フォーマッターの出力のバイト列をドキュメントのエンコーディングで損失無に読めない為に適用しない理由（同上）
const InvalidOutput: FailureReason = {
	Cause: "formatter output is not valid in the document encoding",
	Remedy: undefined,
	Scope: "document",
	CanReport: false,
	IsInstallation: false
};

// VS Code のエンコードが公開の契約に無い例外で終わった為に整形しない理由（同上）
const UnconvertibleText: FailureReason = {
	Cause: "VS Code could not convert the text with the document encoding",
	Remedy: undefined,
	Scope: "document",
	CanReport: false,
	IsInstallation: false
};

// UTF-8 以外のバイト列をエンコーディング宣言でだけ読み，デコードした本文の UTF-8 で診断の列を数える言語（整形仕様 5.1 の不透明なバイトの表に無く，同節のエンコーディング宣言と同 9.2 に従う）
const DeclaredEncodingLangIds: Set<string> = new Set<string>(["python", "ruby"]);

/**
 * ドキュメントの識別と時刻を各記録へ添える
 * 表示するパスと記録の総長 L に対して O(L)
 * @param Doc 対象ドキュメント（起動時は未指定）
 * @param Channel 出力パネル
 * @return 記録と表示の操作
 */
function DocumentOutput(Doc: Vscode.TextDocument|undefined, Channel: Vscode.OutputChannel): OutputLog {
	// 表示用のドキュメント名の取得
	const Relative: string = Doc ? Vscode.workspace.asRelativePath(Doc.uri) : "extension";
	const Name: string = ForDisplay(
		Path.isAbsolute(Relative) || /^[A-Za-z]:[\\/]/.test(Relative) ? Relative.split(/[\\/]/).at(-1) ?? "document" : Relative
	);
	// 記録時点の時刻を付ける操作の返戻
	return {
		Name: Doc ? Name : undefined,
		// 各行に時刻とドキュメント名を付ける出力操作
		appendLine: (Message: string): void => {
			// 改行毎の時刻とドキュメント名の記録
			for(const Line of Message.split(/\r?\n/)) {
				Channel.appendLine(`[${new Date().toLocaleTimeString()}] ${Name}: ${ForDisplay(Line)}`);
			}
			// 終了
			return;
		},
		// 対象の出力パネルの表示操作
		show: (): void => Channel.show(true)
	};
}

/**
 * 診断反映待機の解除関数
 * O(1)
 * @param Key ドキュメントを一意に表す URI
 */
function ClearPendingDiagnostics(Key: string): void {
	// ドキュメントの待機中の診断の取得
	const Pending: PendingDiagnostics|undefined = PendingDiagnostics.get(Key);
	// 待機が無い場合の終了
	if(!Pending) return;
	// ドキュメント変更購読と時間切処理の解除及び待機情報の除去
	Pending.Watcher.dispose();
	clearTimeout(Pending.Timer);
	PendingDiagnostics.delete(Key);
	// 終了
	return;
}

/**
 * 出力パネルへの導線を添えた通知関数（出力パネルは既定で不可視の為，詳細は出力パネルへ書いて通知から開ける様にする）
 * 通知には安全化したドキュメント名と固定文を示し，詳細は出力パネルへ記録する
 * 通知のテキスト長 L に対し O(L)
 * @param Msg 通知の本文
 * @param Show 通知の表示関数
 * @param Channel 出力パネル
 * @param Actions 追加の対処
 */
function NotifyWithOutput(
	Msg: string,
	Show: (Msg: string, ...Items: string[]) => Thenable<string|undefined>,
	Channel: OutputLog,
	...Actions: NotificationAction[]
): void {
	// 出力パネルを開く選択肢
	const Open: string = "Show Output", Titles: string[] = Actions.map((Action: NotificationAction): string => Action.Title);
	const HiddenAt: number = Titles.indexOf("Don't Show Again");
	Titles.splice(HiddenAt < 0 ? Titles.length : HiddenAt, 0, Open);
	void Promise.resolve(Show(Msg, ...Titles)).then(
		(Choice: string|undefined): unknown => {
			// 選択結果の反映
			if(Choice === Open) Channel.show(true);
			// 選択した対処の実行結果の返戻
			else return Actions.find((Action: NotificationAction): boolean => Choice === Action.Title)?.Run();
			// 終了
			return;
		}
	).catch(
		(E: unknown): void => Channel.appendLine(ForDisplay(`notification failed: ${E instanceof Error ? E.message : String(E)}`))
	);
	// 終了
	return;
}

/**
 * 同じドキュメント，又はセッションの同じ理由は１度だけ通知する
 * 理由と URI の総長 L に対して O(L)
 * @param Doc 対象ドキュメント（セッション単位なら未指定）
 * @param Reason 固定文の理由
 * @param Show 通知の表示関数
 * @param Channel 記録先
 * @param Actions 追加の対処
 */
function NotifyReason(
	Doc: Vscode.TextDocument|undefined,
	Reason: string,
	Show: (Msg: string, ...Items: string[]) => Thenable<string|undefined>,
	Channel: OutputLog,
	...Actions: NotificationAction[]
): void {
	// 通知済の理由の記録と重複の判定
	const Key: string|undefined = Doc?.uri.toString();
	const Reasons: Set<string> = Key === undefined ? NotifiedSessionReasons : NotifiedReasons.get(Key) ?? new Set<string>();
	Channel.appendLine(Reason);
	// 通知済の理由の場合の終了
	if(Reasons.has(Reason)) return;
	Reasons.add(Reason);
	if(Key !== undefined) NotifiedReasons.set(Key, Reasons);
	NotifyWithOutput(`Shave Format: ${Channel.Name === undefined ? "" : Channel.Name + ": "}${Reason}`, Show, Channel, ...Actions);
	// 終了
	return;
}

/**
 * CLI の対処を通知と Problems の英文として表示する
 * 本文長 L に対して O(L)
 * @param Text 表示する対処
 * @return 安全化し，先頭と文末を揃えた対処
 */
function DisplayRemedy(Text: string): string {
	// 対処文の表示用の正規化
	const Message: string = ForDisplay(Text).replace(/^[a-z]/, (Initial: string): string => Initial.toUpperCase());
	return Message.endsWith(".") ? Message : Message + ".";
}

/**
 * 成功したドキュメントの理由と，解消した待機上限の通知記録を消す
 * URI の長さ L に対して O(L)
 * @param Key 成功したドキュメントの URI
 */
function ClearSuccessfulNotifications(Key: string): void {
	// ドキュメント毎の理由と待機上限だけの通知記録の解除
	NotifiedReasons.delete(Key);
	NotifiedSessionReasons.delete(`Formatting was not applied: ${QueuedRequestCause}. ${DisplayRemedy(QueuedRequestRemedy)}`);
	// 終了
	return;
}

/**
 * 適用しない理由を先頭行の診断へ反映する
 * 先頭行と理由の総長 L に対して O(L)
 * @param Doc 対象ドキュメント
 * @param Reason 固定文の原因
 * @param Remedy 利用者が実行出来る対処（対処が無ければ未指定）
 * @param Severity 失敗の重大度
 * @param Diagnostics 診断の反映先
 */
function SetFailureDiagnostic(
	Doc: Vscode.TextDocument,
	Reason: string,
	Remedy: string|undefined,
	Severity: Vscode.DiagnosticSeverity,
	Diagnostics: Vscode.DiagnosticCollection
): void {
	// 失敗理由と対処を示す診断の登録
	const Range: Vscode.Range = new Vscode.Range(new Vscode.Position(0, 0), new Vscode.Position(0, Doc.lineAt(0).text.length));
	const Diagnostic: Vscode.Diagnostic = new Vscode.Diagnostic(Range, Reason, Severity);
	Diagnostic.source = "shavefmt";
	if(Remedy) {
		Diagnostic.relatedInformation =
		[new Vscode.DiagnosticRelatedInformation(new Vscode.Location(Doc.uri, Range), DisplayRemedy(Remedy))];
	}
	Diagnostics.set(Doc.uri, [Diagnostic]);
	// 終了
	return;
}

/**
 * 改行変更の情報通知へ設定から戻せる非表示の選択を添える
 * O(1)
 * @param Channel 記録先
 */
function NotifyLineEndings(Channel: OutputLog): void {
	// 宣言済の設定と，成功して適用した改行変更の情報
	const Setting: Vscode.WorkspaceConfiguration = Vscode.workspace.getConfiguration("shavefmt");
	const Reason: string = "Line endings changed from CRLF to LF.";
	Channel.appendLine(Reason);
	if(Setting.get<boolean>("notifyLineEndingChanges", true)) {
		NotifyWithOutput(
			`Shave Format: ${Channel.Name}: ${Reason}`,
			Vscode.window.showInformationMessage,
			Channel,
			{
				Title: "Don't Show Again",
				Run: (): Thenable<void> => Setting.update("notifyLineEndingChanges", false, Vscode.ConfigurationTarget.Global)
			}
		);
	}
	// 終了
	return;
}

/**
 * 実行環境に合う拡張機能の配布対象を案内する
 * @return 必要なパッケージを含む固定文
 */
function InstallationRemedy(): string {
	return `Install the ${process.platform}-${process.arch} package of Shave Format again.`;
}

/**
 * CLI の失敗から通知を許す固定文だけを取り出す
 * 標準エラー長 N に対して O(N)
 * @param Stderr 子プロセスの診断
 * @return 通知に使う固定文の理由
 */
function FailureReason(Stderr: string): FailureReason {
	// リソース不足の固定理由の取得
	const Resource: RegExpMatchArray|null = Stderr.match(
		/^Error: formatting could not be completed \((out of memory or execution resources)\)(?:, left unchanged: [^\r\n]+)?\r?$/m
	);
	// リソース不足の理由と対処の返戻
	if(Resource) return { Cause: Resource[1], Remedy: ResourceRemedy, Scope: "document", CanReport: true, IsInstallation: false };
	// パーサーの初期化失敗の照合
	if(
		/^Error: formatting could not be completed \(parser initialization failed\)(?:, left unchanged: [^\r\n]+)?\r?$/m.test(Stderr)
	) {
		// パーサーの初期化失敗の固定理由の返戻
		return {
			Cause: "parser initialization failed",
			Remedy: InstallationRemedy(),
			Scope: "document",
			CanReport: true,
			IsInstallation: true
		};
	}
	// 不具合に依る停止理由の照合
	if(/^Error: formatter defect, left unchanged: /m.test(Stderr)) {
		// 安全な文字だけの固定の理由に限り，原文とパスを除いて原因へ添える
		const Detail: string|undefined = Stderr.match(/^Error: formatter defect, left unchanged: <stdin>: (.+)$/m)?.[1];
		// 不具合に依る停止理由の返戻
		return {
			Cause: Detail && /^[A-Za-z0-9 ,.'()-]+$/.test(Detail) ? `formatter defect (${Detail})` : "formatter defect",
			Remedy: "Report the issue with the formatter version.",
			Scope: "document",
			CanReport: true,
			IsInstallation: false
		};
	}
	// 未知の本文を通知へ転記しない固定文の返戻
	return {
		Cause: "formatter process failed",
		Remedy: "See Output for details.",
		Scope: "document",
		CanReport: false,
		IsInstallation: false
	};
}

/**
 * 原因と対処を通知し，不具合の報告には原因だけを渡す
 * ドキュメント名と原因及び対処の総長 L に対して O(L)
 * @param ExtensionId 問題の報告先の拡張機能識別子
 * @param Doc 対象ドキュメント
 * @param Reason 原因と対処及び診断・通知・失敗の区分
 * @param Channel 記録先
 * @param Diagnostics 診断の反映先
 */
function NotifyFailure(
	ExtensionId: string,
	Doc: Vscode.TextDocument,
	Reason: FailureReason,
	Channel: OutputLog,
	Diagnostics: Vscode.DiagnosticCollection
): void {
	// 通知の題名と対処の準備
	const Title: string = `Formatting was not applied: ${Reason.Cause}.`, Actions: NotificationAction[] = [];
	// 報告には原因だけを渡し，原文・パス・対処の指示を混ぜない
	if(Reason.CanReport) {
		Actions.push(
			{
				Title: "Report Issue",
				Run: (): Thenable<unknown> =>
				Vscode.commands.executeCommand("workbench.action.openIssueReporter", { extensionId: ExtensionId, issueTitle: Title })
			}
		);
	}
	const Severity: Vscode.DiagnosticSeverity =
	Reason.IsInstallation ? Vscode.DiagnosticSeverity.Error : Vscode.DiagnosticSeverity.Warning;
	if(Reason.Scope === "document") SetFailureDiagnostic(Doc, Title, Reason.Remedy, Severity, Diagnostics);
	NotifyReason(
		Reason.Scope === "session" ? undefined : Doc,
		Reason.Remedy ? `${Title} ${DisplayRemedy(Reason.Remedy)}` : Title,
		Reason.IsInstallation ? Vscode.window.showErrorMessage : Vscode.window.showWarningMessage,
		Channel,
		...Actions
	);
	// 終了
	return;
}

/**
 * 見送の通知関数（同じドキュメントと理由の組毎に成功迄１度だけ知らせる）
 * ドキュメント名と理由の総長 L に対し O(L)
 * @param Doc 見送ったドキュメント
 * @param Reason 見送の原因と CLI の直後の対処
 * @param Channel 出力パネル
 */
function NotifySkip(Doc: Vscode.TextDocument, Reason: SkipReason, Channel: OutputLog): void {
	// 見送の原因の通知文の選択
	// 診断と同じ接頭辞の文面で，ドキュメントと理由を通知する
	const Text: string = /^[A-Za-z0-9 +.-]+$/.test(Reason.Cause) ? Reason.Cause : "unsupported input";
	const Actions: NotificationAction[] = Reason.IsLocated ?
	[{ Title: "Show Problems", Run: (): Thenable<unknown> => Vscode.commands.executeCommand("workbench.actions.view.problems") }] :
	[];
	NotifyReason(
		Doc,
		`Formatting was skipped: ${Text}.${Reason.Remedy ? ` ${DisplayRemedy(Reason.Remedy)}` : ""}`,
		Vscode.window.showInformationMessage,
		Channel,
		...Actions
	);
	// 終了
	return;
}

/**
 * UTF-8 で１文字（コードポイント）を表すバイト数を求める
 * O(1)
 * @param Char 対象の文字
 * @return UTF-8 のバイト数
 */
function Utf8Length(Char: string): number {
	// 対象のコードポイント
	const Point: number = Char.codePointAt(0) ?? 0;
	// コードポイントの範囲毎の UTF-8 のバイト数の返戻
	return Point < 0X80 ? 1 : Point < 0X800 ? 2 : Point < 0X10000 ? 3 : 4; // UTF-8 の１〜３バイトで表す範囲の上限
}

/**
 * `shavefmt` の標準エラーの規約警告から VS Code 診断への変換関数
 * 標準エラー長 S と警告数 W に対し O(S+W log W)
 * @param Doc 対象ドキュメント（範囲の上限調整に行数を使用）
 * @param Stderr `stderr` に出力された全テキスト
 * @param Channel 打切を書く出力パネル
 * @param HasInputBom 診断の原文が入力の先頭の UTF-8 の BOM を含むか
 * @param ByteLength CLI が診断の列を数えるバイト列での１文字（コードポイント）のバイト数
 * @return 主診断と関連情報及び通知する最初の見送（該当行が無ければ空・未指定）
 */
function ParseLintDiagnostics(
	Doc: Vscode.TextDocument,
	Stderr: string,
	Channel: OutputLog,
	HasInputBom: boolean = false,
	ByteLength: (Char: string) => number = Utf8Length
): ParsedDiagnostics {
	// 位置付とドキュメント全体の警告形式及び診断上限
	const LocatedPattern: RegExp = /^\[(notice|skip|warn)\] <stdin>(?::(\d+):(\d+))?: (.+)$/;
	const LastRow: number = Math.max(0, Doc.lineCount - 1), Warnings: LintRecord[] = [];
	let HasLocatedSkip: boolean = false, Matched: number = 0, Previous: RegExpExecArray|null = null;
	let FirstSkip: RegExpExecArray|undefined, PreviousRecord: LintRecord|undefined, Remedy: string|undefined;
	// LF で完結した標準エラーの行だけの走査
	for(const Line of Stderr.slice(0, Stderr.lastIndexOf("\n") + 1).split(/\r?\n/)) {
		if(Line.startsWith("[notice] ")) Channel.appendLine(ForDisplay(Line));
		// 位置付警告の照合と上限迄の保存
		const Located: RegExpExecArray|null = LocatedPattern.exec(Line);
		if(!Located) {
			Previous = null;
			PreviousRecord = undefined;
			continue;
		}
		const IsRemedy: boolean = Located[1] === "notice" && Previous?.[1] === "skip" &&
		(!Located[2] || Located[2] === Previous[2] && Located[3] === Previous[3]); // キャプチャグループの２は行，３は行内のバイト位置
		if(Located[1] === "skip" && !FirstSkip) FirstSkip = Located;
		if(IsRemedy) {
			if(Previous && ParseNotices.has(Located[4])) {
				// 解析の付加診断は `; ` の前を見送の原因，後を対処とし，原因を２度述べない
				const Separator: number = Located[4].indexOf("; ");
				Previous[4] = Located[4].slice(0, Separator);
				if(PreviousRecord) PreviousRecord.Msg = Previous[4];
				Located[4] = Located[4].slice(Separator + 2);
			}
			if(Previous === FirstSkip) Remedy = Located[4];
		}
		const Position: RegExpExecArray = IsRemedy && !Located[2] && Previous ? Previous : Located;
		Previous = Located;
		PreviousRecord = undefined;
		if(Located[1] !== "skip" && !Located[2] && !IsRemedy || ++Matched > DiagnosticMax) continue;
		if(Located[1] === "skip" && Located[2]) HasLocatedSkip = true;
		PreviousRecord = {
			Row: Math.max(parseInt(Position[2] ?? "1", 10) - 1, 0),
			Col: Math.max(0, parseInt(Position[3] ?? "1", 10) - 1),
			Msg: Located[4],
			IsNotice: Located[1] === "notice",
			IsSkip: Located[1] === "skip",
			IsLocated: !!Position[2]
		};
		Warnings.push(PreviousRecord);
	}
	// 診断打切時の総件数の通知
	if(Matched > DiagnosticMax) Channel.appendLine(`diagnostics truncated at ${DiagnosticMax} of ${Matched}`);
	// 位置順への整列と換算状態の初期化
	Warnings.sort(
		(Lhs: LintRecord, Rhs: LintRecord): number =>
		Lhs.Row - Rhs.Row || Lhs.Col - Rhs.Col || Number(Lhs.IsLocated) - Number(Rhs.IsLocated)
	);
	const Diagnostics: Vscode.Diagnostic[] = [];
	let Row: number = -1, Text: string = "", ByteAt: number = 0, CharAt: number = 0;
	// 位置順の警告走査
	for(let Idx: number = 0; Idx < Warnings.length;) {
		const Warning: LintRecord = Warnings[Idx], BoundedRow: number = Math.min(Warning.Row, LastRow);
		if(BoundedRow != Row) {
			// 現在行の本文と換算状態の更新
			Row = BoundedRow;
			Text = Doc.lineAt(Row).text;
			ByteAt = CharAt = 0;
		}
		const Target: number = Math.max(0, Warning.Col - (HasInputBom && !Warning.Row ? 3 : 0));
		// 対象のバイト位置迄の文字を進める UTF-16 位置への増分換算
		while(ByteAt < Target && CharAt < Text.length) {
			const Char: string = Text.slice(CharAt, CharAt + ((Text.codePointAt(CharAt) ?? 0) > 0XFFFF ? 2 : 1));
			ByteAt += ByteLength(Char);
			CharAt += Char.length;
		}
		// 位置付の診断は語又は１文字，位置の無い見送は先頭行全体を範囲にする
		const Position: Vscode.Position = new Vscode.Position(Row, Math.min(CharAt, Text.length));
		const End: number = Math.min(Position.character + ((Text.codePointAt(Position.character) ?? 0) > 0XFFFF ? 2 : 1), Text.length);
		const Range: Vscode.Range = Warning.IsLocated ?
		Doc.getWordRangeAtPosition(Position) ?? new Vscode.Range(Position, new Vscode.Position(Row, End)) :
		new Vscode.Range(new Vscode.Position(0, 0), new Vscode.Position(0, Text.length));
		const Primary: Vscode.Diagnostic[] = [], Notices: Vscode.DiagnosticRelatedInformation[] = [];
		// 同じ原位置の主診断と対処を１度だけ纏める
		do {
			const Record: LintRecord = Warnings[Idx++];
			if(Record.IsNotice) {
				Notices.push(new Vscode.DiagnosticRelatedInformation(new Vscode.Location(Doc.uri, Range), DisplayRemedy(Record.Msg)));
			} else {
				const Diagnostic: Vscode.Diagnostic = new Vscode.Diagnostic(
					Range,
					ForDisplay(Record.IsSkip ? `Formatting was skipped: ${Record.Msg}.` : Record.Msg),
					Record.IsSkip || Record.Msg.startsWith("Review:") ? Vscode.DiagnosticSeverity.Information : Vscode.DiagnosticSeverity.Warning
				);
				Diagnostic.source = "shavefmt";
				Primary.push(Diagnostic);
			}
		} while(
			Idx < Warnings.length && Warnings[Idx].Row == Warning.Row && Warnings[Idx].Col == Warning.Col &&
			Warnings[Idx].IsLocated === Warning.IsLocated
		);
		// 対処の配列は主診断で共有し，主が無い対処だけ情報の診断にする
		if(Primary.length) for(const Diagnostic of Primary) {
			if(Notices.length) Diagnostic.relatedInformation = Notices;
			Diagnostics.push(Diagnostic);
		} else for(const Notice of Notices) {
			const Diagnostic: Vscode.Diagnostic = new Vscode.Diagnostic(Range, Notice.message, Vscode.DiagnosticSeverity.Information);
			Diagnostic.source = "shavefmt";
			Diagnostics.push(Diagnostic);
		}
	}
	// 診断と最初の見送の原因・対処の返戻
	return { Diagnostics, Skip: FirstSkip ? { Cause: FirstSkip[4], Remedy, IsLocated: HasLocatedSkip } : undefined };
}

/**
 * 損失無でエンコード出来る UTF-16 の本文かを確認する
 * 本文のコードユニット数 N に対して O(N)，追加の領域は O(1)
 * @param Text 対象の本文
 * @return 対を成さないサロゲートを含まない場合は `true`
 */
function IsWellFormedUtf16(Text: string): boolean {
	// UTF-16 のサロゲート対の検査
	for(let Idx: number = 0; Idx < Text.length; ++Idx) {
		const Unit: number = Text.charCodeAt(Idx);
		if(Unit > 0XD7FF && Unit < 0XDC00) { // 上位サロゲートのコードユニットの範囲
			const Next: number = Text.charCodeAt(Idx + 1);
			// 上位に対応する下位サロゲートが無い場合の返戻
			if(!(Next > 0XDBFF && Next < 0XE000)) return false; // 対に為る下位サロゲートの範囲
			++Idx;
		// 対応する上位の無い下位サロゲートの返戻
		} else if(Unit > 0XDBFF && Unit < 0XE000) return false;
	}
	// 本文全体を損失無で変換出来る場合の返戻
	return true;
}

/**
 * VS Code が保存するのと同じく本文をエンコードする
 * 本文長 N に対して O(N)
 * @param Text エンコードする本文
 * @param Encoding ドキュメントのエンコーディング
 * @param Channel 例外を書く出力パネル
 * @return エンコードしたバイト列（公開の契約に無い例外で終わった場合は未指定）
 */
async function EncodeText(Text: string, Encoding: string, Channel: OutputLog): Promise<Buffer|undefined> {
	// 指定のエンコーディングでのエンコード
	try {
		// エンコードしたバイト列の返戻
		return Buffer.from(await Vscode.workspace.encode(Text, { encoding: Encoding }));
	} catch(E: unknown) {
		// 例外を外へ出さずに記録する
		Channel.appendLine(`VS Code encode failed: ${E instanceof Error ? E.message : String(E)}`);
		// エンコード出来ない事を示す返戻
		return undefined;
	}
}

/**
 * VS Code がファイルを読むのと同じくバイト列をデコードする
 * バイト数 N に対して O(N)
 * @param Bytes デコードするバイト列
 * @param Encoding デコードのエンコーディング
 * @param Channel 例外を書く出力パネル
 * @return デコードした本文，又はバイナリーと見做す理由
 */
async function DecodeText(Bytes: Uint8Array, Encoding: string, Channel: OutputLog): Promise<string|FailureReason> {
	// 指定のエンコーディングでのデコード
	try {
		// デコードした本文の返戻
		return await Vscode.workspace.decode(Bytes, { encoding: Encoding });
	} catch(E: unknown) {
		// 例外を外へ出さずに記録する
		Channel.appendLine(`VS Code decode failed: ${E instanceof Error ? E.message : String(E)}`);
		// 公開の契約でデコードの例外はバイナリーの内容を示す為，種別を問わずバイナリーと見做す返戻
		return BinaryText;
	}
}

/**
 * VS Code がファイルを読むのと同じくバイト列をデコードし，保存すると同じバイト列に戻る本文だけを返す
 * バイト数 N に対して O(N)
 * @param Bytes デコードするバイト列
 * @param Encoding デコードと再エンコードのエンコーディング
 * @param Mismatch 再エンコードしたバイト列が元と異なる場合の理由
 * @param Channel 例外を書く出力パネル
 * @return デコードした本文，又は損失無に読めない理由
 */
async function DecodeExact(Bytes: Uint8Array, Encoding: string, Mismatch: FailureReason, Channel: OutputLog):
Promise<string|FailureReason> {
	// デコードした本文
	const Text: string|FailureReason = await DecodeText(Bytes, Encoding, Channel);
	// デコード出来ない場合の返戻
	if(typeof Text !== "string") return Text;
	// 置換文字への置換等で元のバイト列へ戻らない本文の拒否
	const Stored: Buffer|undefined = await EncodeText(Text, Encoding, Channel);
	// 往復の結果に応じた本文又は理由の返戻
	return Stored === undefined ? UnconvertibleText : Stored.equals(Bytes) ? Text : Mismatch;
}

/**
 * CLI が診断の列を数えるのと同じく，文字毎のバイト数を求める
 * 本文のコードユニット数 N に対して O(N)
 * @param Text 診断を置く本文
 * @param Encoding CLI へ不透明なバイトとして渡したバイト列のエンコーディング（UTF-8 で数える場合は未指定）
 * @param Channel 例外を書く出力パネル
 * @return １文字のバイト数を返す操作（公開の契約に無い例外でエンコード出来ない場合は未指定）
 */
async function ColumnWidths(Text: string, Encoding: string|undefined, Channel: OutputLog):
Promise<((Char: string) => number)|undefined> {
	// ASCII 以外の文字の重複無の一覧（一致を１つずつ集合へ入れ，メモリーを異なる文字の数に比例させる）
	const Unique: Set<string> = new Set<string>();
	if(Encoding !== undefined) for(const Match of Text.matchAll(/[^\0-\x7F]/gu)) Unique.add(Match[0]);
	const Chars: string[] = [...Unique];
	// UTF-8 で数える本文と ASCII だけの本文の返戻
	if(Encoding === undefined || !Chars.length) return Utf8Length;
	// 不透明なバイトの読みは 0x00~0x7F を ASCII の文字だけに使うエンコーディングを前提とする為（整形仕様 5.1），LF で区切って１度にエンコードする
	const Encoded: Buffer|undefined = await EncodeText(Chars.join("\n"), Encoding, Channel);
	// エンコード出来ない場合の返戻
	if(Encoded === undefined) return undefined;
	// 文字毎のバイト数を LF の位置で切り分ける
	const Widths: Map<string, number> = new Map<string, number>();
	let Start: number = 0;
	for(const Char of Chars) {
		const End: number = Encoded.indexOf(0XA, Start); // LF のバイト
		Widths.set(Char, (End < 0 ? Encoded.length : End) - Start);
		Start = End + 1;
	}
	// ASCII を１バイト，其の他をエンコードしたバイト数とする操作の返戻
	return (Char: string): number => Widths.get(Char) ?? 1;
}

/**
 * `shavefmt` バイナリーの起動に依るドキュメント整形関数
 * 入力のテキスト長 B，警告数 W，警告のテキスト長 L，子プロセスの費用 Q に対し O(B + W log(W + 1) + L + Q)
 * @param ExtensionId 問題の報告先の拡張機能識別子
 * @param Doc 整形対象の VS Code ドキュメント
 * @param BinaryPath `shavefmt` バイナリーの絶対パス
 * @param Token 整形の取消の合図（保存の繰返等で古い要求を取り消す）
 * @param Channel 失敗時のログ出力先
 * @param Diagnostics 規約警告を反映する `DiagnosticCollection`
 * @return 整形結果の `TextEdit` 配列（変更無・失敗・取消の時は空配列）
 */
async function Format(
	ExtensionId: string,
	Doc: Vscode.TextDocument,
	BinaryPath: string,
	Token: Vscode.CancellationToken,
	Channel: OutputLog,
	Diagnostics: Vscode.DiagnosticCollection
): Promise<Vscode.TextEdit[]> {
	// ドキュメント別の古い診断反映待機の解除と原文状態の取得
	const Key: string = Doc.uri.toString();
	ClearPendingDiagnostics(Key);
	const Configured: unknown = Vscode.workspace.getConfiguration("shavefmt", Doc).get<unknown>("chars", DefaultMaxChars);
	const Original: string = Doc.getText(), OriginalVersion: number = Doc.version;
	// 行幅の検証と入力構築（改行様式を変えずに渡し，LF の出力を其の儘使う）
	const IsValidChars: boolean = typeof Configured === "number" && Number.isSafeInteger(Configured) && Configured > -1;
	if(!IsValidChars) {
		const Setting: string = "shavefmt.chars";
		Channel.appendLine("shavefmt.chars must be a non-negative integer; using 128");
		if(!NotifiedSettings.has(Setting)) {
			NotifiedSettings.add(Setting);
			NotifyWithOutput(
				`Shave Format: ${Channel.Name}: shavefmt.chars must be a non-negative integer; using 128.`,
				Vscode.window.showWarningMessage,
				Channel,
				{
					Title: "Open Settings",
					Run: (): Thenable<unknown> => Vscode.commands.executeCommand("workbench.action.openSettings", Setting)
				}
			);
		}
	}
	// エンコードで原文の値を失う本文は，子プロセスへ渡さない
	if(!IsWellFormedUtf16(Original)) {
		const Parsed: ParsedDiagnostics = ParseLintDiagnostics(
			Doc,
			"[skip] <stdin>: unpaired UTF-16 surrogate\n" +
			"[notice] <stdin>: Replace unpaired UTF-16 surrogates with the intended Unicode characters and retry.\n",
			Channel
		);
		Diagnostics.set(Doc.uri, Parsed.Diagnostics);
		if(Parsed.Skip) NotifySkip(Doc, Parsed.Skip, Channel);
		// 原文のコードユニットを保持し，編集無の返戻
		return [];
	}
	// VS Code が保存するのと同じバイト列を渡し，CLI がディスク上のファイルと同じ入力を読む（整形仕様 3.2，5.1）
	const InputBuf: Buffer|undefined = await EncodeText(Original, Doc.encoding, Channel);
	// 保存すると本文が変わるドキュメントは，整形の編集で未保存の本文を壊さない様に子プロセスへ渡さない（整形仕様 2.1）
	// デコードした本文が原文と一致すれば再エンコードも元のバイト列に一致する為，原文との比較だけで判定する
	const Stored: string|FailureReason =
	InputBuf === undefined ? UnconvertibleText : await DecodeText(InputBuf, Doc.encoding, Channel);
	if(InputBuf === undefined || Stored !== Original) {
		NotifyFailure(ExtensionId, Doc, typeof Stored === "string" ? UnrepresentableText : Stored, Channel, Diagnostics);
		// 原文を保持し，編集無の返戻
		return [];
	}
	// BOM で読む入力は，CLI が BOM のエンコーディングで読み，BOM 無の UTF-8 で出力する（整形仕様 5.1）
	const HasInputBom: boolean = InputBuf[0] === 0XEF && InputBuf[1] === 0XBB && InputBuf[2] === 0XBF;
	const HasBom: boolean =
	HasInputBom || InputBuf[0] === 0XFF && InputBuf[1] === 0XFE || InputBuf[0] === 0XFE && InputBuf[1] === 0XFF;
	// 子プロセスが受け取るバイト列で CLI と同じ上限を超える入力の見送
	if(InputBuf.length > MaxInputBytes) {
		const Parsed: ParsedDiagnostics =
		ParseLintDiagnostics(Doc, `[skip] <stdin>: input exceeds size limit\n[notice] <stdin>: ${SizeLimitRemedy}\n`, Channel);
		Diagnostics.set(Doc.uri, Parsed.Diagnostics);
		if(Parsed.Skip) NotifySkip(Doc, Parsed.Skip, Channel);
		// 上限超過ドキュメントへの編集無の返戻
		return [];
	}
	// VS Code の言語の ID と，JavaScript の読みの目標・Ruby の ERB のテンプレートを定める拡張子での指定と子プロセスの実行
	const Ext: string = Path.extname(Doc.fileName).toLowerCase();
	const Lang: string =
	Doc.languageId === "javascript" && Ext === ".mjs" ? "mjs" : Doc.languageId === "javascript" && Ext === ".cjs" ?
	"cjs" :
	Doc.languageId === "ruby" && Ext === ".erb" ? "erb" : Doc.languageId;
	const Result: ProcessResult = await RunFormatter(
		BinaryPath,
		InputBuf,
		Key,
		Lang,
		typeof Configured === "number" && IsValidChars ? Configured : DefaultMaxChars,
		Token,
		Channel
	);
	// 取消要求の通知無の返戻
	if(Result.Kind === "cancelled") return [];
	// 起動又は受信失敗時の通知と診断
	if(Result.Kind !== "completed") {
		// 起動と受信の失敗種別から通知する固定理由の選択
		const GetReason: () => FailureReason = (): FailureReason => {
			// 失敗種別毎の理由と対処の返戻
			switch(Result.Kind) {
			case "busy":
				return { Cause: QueuedRequestCause, Remedy: QueuedRequestRemedy, Scope: "session", CanReport: false, IsInstallation: false };
			case "overflow":
				return {
					Cause: "formatter returned more output than its limit",
					Remedy: "Report the issue with the formatter version.",
					Scope: "document",
					CanReport: true,
					IsInstallation: false
				};
			case "spawnError":
				if(ResourceErrorCodes.has(Result.ErrorCode ?? "")) {
					// リソース不足の理由の返戻
					return {
						Cause: "out of memory or execution resources",
						Remedy: ResourceRemedy,
						Scope: "transient",
						CanReport: true,
						IsInstallation: false
					};
				}
			}
			// 導入状態を確認する起動失敗の理由の返戻
			return {
				Cause: "formatter could not start",
				Remedy: InstallationRemedy(),
				Scope: "transient",
				CanReport: false,
				IsInstallation: true
			};
		};
		NotifyFailure(ExtensionId, Doc, GetReason(), Channel, Diagnostics);
		// 起動又は受信失敗時の編集無の返戻
		return [];
	}
	// 異常終了時の理由の記録と診断
	if(Result.Code ?? 1) {
		const Status: string = Result.Signal ? `terminated by signal ${Result.Signal}` : `exited with code ${Result.Code}`;
		const Msg: string = Result.Stderr.trim();
		Channel.appendLine(`shavefmt ${Status}${Msg ? ": " + Msg : ""}`);
		const Reason: FailureReason = Result.Signal ?
		{
			Cause: "formatter crashed",
			Remedy: "Report the issue with the formatter version.",
			Scope: "document",
			CanReport: true,
			IsInstallation: false
		} :
		FailureReason(Result.Stderr);
		NotifyFailure(ExtensionId, Doc, Reason, Channel, Diagnostics);
		// 整形失敗時の編集無の返戻
		return [];
	}
	// 規約警告と改行様式の通知（フォーマッターが出す）及び整形結果
	const StderrText: string = Result.Stderr, FormattedBuf: Buffer = Result.Stdout;
	const IsWhole: boolean = FormattedBuf.equals(InputBuf);
	// BOM で読んだ入力は BOM 無の UTF-8 で，其の他は入力と同じエンコーディングで出力する為（整形仕様 5.1），出力を其のエンコーディングで読む
	const Formatted: string|FailureReason =
	IsWhole ? Original : await DecodeExact(FormattedBuf, HasBom ? "utf8" : Doc.encoding, InvalidOutput, Channel);
	// CLI の列は，デコードして読んだ本文では UTF-8 の，不透明なバイトとして読んだ本文では渡したバイト列のバイト数で数える（整形仕様 5.1，9.2）
	const Widths: ((Char: string) => number)|undefined = typeof Formatted === "string" ?
	await ColumnWidths(
		Formatted,
		HasBom || Doc.encoding === "utf8" || DeclaredEncodingLangIds.has(Doc.languageId) ? undefined : Doc.encoding,
		Channel
	) :
	undefined;
	// 子プロセス中にドキュメントが変わった場合の旧診断解除
	if(Doc.version != OriginalVersion || Doc.getText() !== Original) {
		Diagnostics.delete(Doc.uri);
		// 変更後のドキュメントへの編集無の返戻
		return [];
	}
	// VS Code がバイナリーと見做す出力と，保存すると同じバイト列に戻らない出力は本文として読めない為，適用しない（整形仕様 2.1，5.1）
	if(typeof Formatted !== "string" || Widths === undefined) {
		NotifyFailure(ExtensionId, Doc, typeof Formatted === "string" ? UnconvertibleText : Formatted, Channel, Diagnostics);
		// 原文を保持し，編集無の返戻
		return [];
	}
	// 本文と同一の成功，又は入力全体の見送返戻なら編集を行わない
	if(Formatted === Original) {
		// 見送理由の通知と整形済ドキュメントへの診断反映（BOM 付の入力の見送の位置は BOM を含む入力の位置）
		const Parsed: ParsedDiagnostics = ParseLintDiagnostics(Doc, StderrText, Channel, IsWhole && HasInputBom, Widths);
		if(Parsed.Skip) NotifySkip(Doc, Parsed.Skip, Channel);
		else ClearSuccessfulNotifications(Key);
		Diagnostics.set(Doc.uri, Parsed.Diagnostics);
		// 原文と同一の場合の返戻
		return [];
	}
	// VS Code が１つの改行様式で表せる本文だけを適用する
	let OutputEol: Vscode.EndOfLine|undefined;
	for(const Ending of Formatted.matchAll(/\r\n|\r|\n/g)) {
		const NextEol: Vscode.EndOfLine = Ending[0] === "\r\n" ? Vscode.EndOfLine.CRLF : Vscode.EndOfLine.LF;
		if(Ending[0] === "\r" || OutputEol !== undefined && OutputEol != NextEol) {
			const Reason: string = Ending[0] === "\r" ?
			"Formatting was not applied: VS Code cannot preserve lone CR inside literals." :
			"Formatting was not applied: preserving CR in multiline literals would mix LF and CRLF.";
			const Remedy: string = "Change the document to LF and retry; this also changes CR characters inside literals.";
			SetFailureDiagnostic(Doc, Reason, Remedy, Vscode.DiagnosticSeverity.Warning, Diagnostics);
			NotifyReason(
				Doc,
				`${Reason} ${Remedy}`,
				Vscode.window.showWarningMessage,
				Channel,
				{
					Title: "Change End of Line Sequence",
					Run: async (): Promise<unknown> => {
						// 対象ドキュメントの表示と改行選択
						await Vscode.window.showTextDocument(Doc);
						// 対象ドキュメントの改行選択の返戻
						return Vscode.commands.executeCommand("workbench.action.editor.changeEOL");
					}
				}
			);
			// 検証済の逐語内容を保持出来ない本文への編集無の返戻
			return [];
		}
		OutputEol = NextEol;
	}
	// 改行の無い本文は現在の様式を保つ
	OutputEol ??= Doc.eol;
	const IsEolChanging: boolean = OutputEol != Doc.eol;
	const IsChangingToLf: boolean = Doc.eol == Vscode.EndOfLine.CRLF && OutputEol == Vscode.EndOfLine.LF;
	// 編集適用後の診断更新購読
	const ApplyWatcher: Vscode.Disposable = Vscode.workspace.onDidChangeTextDocument(
		(Event: Vscode.TextDocumentChangeEvent): void => {
			// 対象外ドキュメントの変更時の返戻
			if(Event.document.uri.toString() !== Key) return;
			// 整形結果を適用済か
			const IsApplied: boolean = Event.document.getText() === Formatted;
			// 改行様式の切替と本文の置換を別のバージョンで適用するエディターの途中のバージョンを待つ場合の終了
			if(!IsApplied && IsEolChanging && Event.document.version == OriginalVersion + 1) return;
			// 対象ドキュメントの待機解除と変更内容に応じた診断更新
			ClearPendingDiagnostics(Key);
			if(!IsApplied || Event.document.version > OriginalVersion + (IsEolChanging ? 2 : 1)) {
				Diagnostics.delete(Event.document.uri);
				// 整形結果と異なるバージョンの診断を消した場合の終了
				return;
			}
			// 適用を確認した改行様式の変更だけを通知
			if(IsChangingToLf) NotifyLineEndings(Channel);
			// 整形結果への診断反映
			ClearSuccessfulNotifications(Key);
			Diagnostics.set(Event.document.uri, ParseLintDiagnostics(Event.document, StderrText, Channel, false, Widths).Diagnostics);
			// 終了
			return;
		}
	);
	// 編集適用待機の時間切とドキュメント毎の待機情報の登録
	const Timer: ReturnType<typeof setTimeout> = setTimeout((): void => ClearPendingDiagnostics(Key), DiagnosticWaitMs);
	PendingDiagnostics.set(Key, { Watcher: ApplyWatcher, Timer });
	// ドキュメント全体の置換範囲
	const FullRange: Vscode.Range = new Vscode.Range(new Vscode.Position(0, 0), Doc.positionAt(Original.length));
	// 整形後のドキュメントへの置換と，検証済の本文に一致する改行様式への切替
	const Edits: Vscode.TextEdit[] = [Vscode.TextEdit.replace(FullRange, Formatted)];
	if(IsEolChanging) Edits.push(Vscode.TextEdit.setEndOfLine(OutputEol));
	// 置換の編集の返戻
	return Edits;
}

/**
 * 実行 OS とアーキテクチャに対応する `shavefmt` バイナリーのパスを求める
 * パス長 P に対し O(P)
 * @param ExtensionPath 拡張機能のインストールルート
 * @return バイナリーの絶対パス
 */
function ResolveBinPath(ExtensionPath: string): string {
	// Windows ARM64 ではエミュレーションで動く配布済の x64 バイナリーを選択
	const Arch: string = process.platform === "win32" && process.arch === "arm64" ? "x64" : process.arch;
	// 配布済の実行ファイルのパスの返戻
	return Path.join(ExtensionPath, "bin", `shavefmt-${process.platform}-${Arch}${process.platform === "win32" ? ".exe" : ""}`);
}

/**
 * 拡張機能の起動処理関数（全対応言語への整形プロバイダー登録）
 * 登録する言語数 L に対し O(L)
 * @param Ctx 拡張機能のコンテキスト
 */
export function activate(Ctx: Vscode.ExtensionContext): void {
	// 出力パネル・診断集合・実行バイナリーの準備
	const Channel: Vscode.OutputChannel = Vscode.window.createOutputChannel("Shave Format");
	Ctx.subscriptions.push(Channel);
	const Diagnostics: Vscode.DiagnosticCollection = Vscode.languages.createDiagnosticCollection("shaveformat");
	Ctx.subscriptions.push(Diagnostics);
	const StartupLog: OutputLog = DocumentOutput(undefined, Channel), BinaryPath: string = ResolveBinPath(Ctx.extensionPath);
	const MissingBinary: string =
	`Bundled formatter for ${process.platform}-${process.arch} was not found. ${InstallationRemedy()}`;
	if(!FileSystem.existsSync(BinaryPath)) {
		StartupLog.appendLine(`shavefmt binary not found: ${BinaryPath}`);
		NotifyReason(undefined, MissingBinary, Vscode.window.showErrorMessage, StartupLog);
	}
	// ドキュメント終了時の状態解放登録
	Ctx.subscriptions.push(
		Vscode.workspace.onDidCloseTextDocument(
			(Doc: Vscode.TextDocument): void => {
				// ドキュメント固有状態の解放
				const Key: string = Doc.uri.toString();
				NotifiedReasons.delete(Key);
				ClearPendingDiagnostics(Key);
				// 診断情報の破棄
				Diagnostics.delete(Doc.uri);
				// 終了
				return;
			}
		)
	);
	// 拡張機能終了時の残存待機解放
	Ctx.subscriptions.push(
		{
			/**
			 * 残存する診断反映待機を全て解除する
			 * 保留する診断数 D に対し O(D)
			 */
			dispose(): void {
				// 全ドキュメントの残存待機の解除
				for(const Key of [...PendingDiagnostics.keys()]) ClearPendingDiagnostics(Key);
				NotifiedReasons.clear();
				NotifiedSettings.clear();
				NotifiedSessionReasons.clear();
				// 終了
				return;
			}
		}
	);
	// 全対応言語で共有する整形プロバイダーの構築と登録
	const Provider: Vscode.DocumentFormattingEditProvider = {
		/**
		 * ドキュメント整形結果の編集列を提供する
		 * 入力のテキスト長 B，警告数 W，警告のテキスト長 L，子プロセスの費用 Q に対し O(B + W log(W + 1) + L + Q)
		 * @param Doc 整形対象ドキュメント
		 * @param Settings エディターの整形設定
		 * @param Token 取消の合図
		 * @return ドキュメントへ適用する編集列
		 */
		provideDocumentFormattingEdits(Doc: Vscode.TextDocument, Settings: Vscode.FormattingOptions, Token: Vscode.CancellationToken):
		Promise<Vscode.TextEdit[]> {
			// ドキュメント別の出力先の準備
			const Log: OutputLog = DocumentOutput(Doc, Channel);
			if(!FileSystem.existsSync(BinaryPath)) {
				ClearPendingDiagnostics(Doc.uri.toString());
				Log.appendLine(`shavefmt binary not found: ${BinaryPath}`);
				NotifyReason(undefined, MissingBinary, Vscode.window.showErrorMessage, Log);
				// 実行出来ない場合の編集無の返戻
				return Promise.resolve([]);
			}
			// 整形の編集の返戻
			return Format(Ctx.extension.id, Doc, BinaryPath, Token, Log, Diagnostics);
		}
	};
	Ctx.subscriptions.push(
		Vscode.languages.registerDocumentFormattingEditProvider(
			SupportedLangIds.flatMap(
				(Language: string): Vscode.DocumentFilter[] =>
				["file", "untitled"].map((Scheme: string): Vscode.DocumentFilter => ({ language: Language, scheme: Scheme }))
			),
			Provider
		)
	);
	// 終了
	return;
}
