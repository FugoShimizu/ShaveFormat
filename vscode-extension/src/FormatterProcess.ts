import { HiddenDisplayRanges } from "./HiddenDisplay";
import type { CancellationToken, OutputChannel } from "vscode";
import * as ChildProcess from "child_process";

// 実行結果と，結果を適用しない終了の区別
export type ProcessResult =
{ Kind: "completed", Code: number|null, Signal: NodeJS.Signals|null, Stdout: Buffer, Stderr: string }| // `Code` の `null` は終了コード無，`Signal` の `null` は終了シグナル無
{ Kind: "busy"|"cancelled"|"overflow" }|{ Kind: "spawnError", ErrorCode: string|undefined }; // 起動失敗のコード（取得出来なければ未指定）

export const MaxInputBytes: number = 0X1000000; // フォーマッターの入力上限 (16 MiB)

// 待機処理
interface PendingProcess { IsQueued: boolean, IsStartSuccessful(): boolean } // 待機処理の起動関数

// ドキュメント別取消と待機順の状態（独立したコマンドラインは直列に呼び，保持する入力の受理をコマンドラインへ集約する）
const Running: Map<string, () => void> = new Map<string, () => void>();
const MaxPendingBytes: number = MaxInputBytes; // 実行・待機で保持する入力と待機情報の見積総量上限

export const QueuedRequestCause: string = `too many formatting requests are queued (${MaxPendingBytes / 0X100000} MiB total)`; // 待機上限の原因
export const QueuedRequestRemedy: string = "Format again after current requests finish."; // 待機上限の対処

// 待機列の上限と消費量
const MinRequestBytes: number = 1024; // 空の入力でも待機情報の費用を計上する最低量
const TerminationGraceMs: number = 1_000; // 子プロセスの終了猶予１秒
const MaxRetainedHead: number = 63; // 待機列を詰めずに保持する消費済先頭数
const PendingProcesses: PendingProcess[] = [];
let ActiveProcesses: number = 0;
let PendingBytes: number = 0;
let DiscardedPending: number = 0;
let PendingHead: number = 0;
// 不正な UTF-16 と ASCII の制御文字は受信側の条件として共通の範囲へ加える
const HiddenDisplay: RegExp = new RegExp("[\\u0000-\\u001F\\u007F\\uD800-\\uDFFF" + HiddenDisplayRanges + "]", "gu");

/**
 * パス・診断の表示に制御文字や不可視文字を混ぜない
 * CLI の `FileIO::ForDisplay` と同じ範囲を `?` へ置き換える
 * テキスト長 L に対し O(L)
 * @param Text 表示用のテキスト
 * @return 通常の文字を保持した安全な表示
 */
export function ForDisplay(Text: string): string {
	// 制御文字・不可視文字・不正な UTF-16 の置換結果の返戻
	return Text.replace(HiddenDisplay, "?");
}

/**
 * UTF-8 の先頭バイトから，最初の継続バイトの下限を取得する
 * O(1)
 * @param Lead 先頭バイト
 * @return 過長な表現を除く，境界を含まない下限
 */
function GetContinuationLowerBound(Lead: number): number {
	// 先頭バイト毎の下限の選択
	switch(Lead) {
	case 0XE0:
		return 0X9F;
	case 0XF0:
		return 0X8F;
	default:
		return 0X7F;
	}
}

/**
 * UTF-8 の先頭バイトから，最初の継続バイトの上限を取得する
 * O(1)
 * @param Lead 先頭バイト
 * @return サロゲートと範囲外を除く，境界を含まない上限
 */
function GetContinuationUpperBound(Lead: number): number {
	// 先頭バイト毎の上限の選択
	switch(Lead) {
	case 0XED:
		return 0XA0;
	case 0XF4:
		return 0X90;
	default:
		return 0XC0;
	}
}

/**
 * 診断バイト列の不正な UTF-8 を１バイト毎に `?` へ置き換える
 * 行境界は診断の読取迄保ち，表示時の制御文字の置換は `ForDisplay` に委ねる
 * バイト数 B に対し O(B)
 * @param Bytes 受信済の診断バイト列
 * @return 不正なバイトを安全な文字へ置き換えた診断
 */
function DecodeDiagnostics(Bytes: Buffer): string {
	// UTF-8 の診断バイト列の走査の準備
	const Pieces: string[] = [];
	let Start: number = 0;
	for(let Pos: number = 0; Pos < Bytes.length;) {
		const Lead: number = Bytes[Pos];
		if(Lead < 0X80) { // ASCII の１バイトの範囲
			++Pos;
			continue;
		}
		const Len: number = Lead < 0XC2 || Lead > 0XF4 ? 0 : Lead < 0XE0 ? 2 : Lead < 0XF0 ? 3 : 4; // UTF-8 の先頭バイトと２〜４バイトの長さ
		let IsValid: boolean = !!Len && Pos + Len <= Bytes.length;
		for(let Idx: number = 1; IsValid && Idx < Len; ++Idx) {
			const Byte: number = Bytes[Pos + Idx], Lo: number = Idx > 1 ? 0X7F : GetContinuationLowerBound(Lead); // 継続バイトの下限（過長な表現を除く）
			const Hi: number = Idx > 1 ? 0XC0 : GetContinuationUpperBound(Lead); // 継続バイトの上限（サロゲートと範囲外を除く）
			IsValid = Byte > Lo && Byte < Hi;
		}
		if(IsValid) Pos += Len;
		else {
			Pieces.push(Bytes.subarray(Start, Pos).toString("utf8"), "?");
			Start = ++Pos;
		}
	}
	Pieces.push(Bytes.subarray(Start).toString("utf8"));
	// 妥当な文字と行境界を保持した診断の返戻
	return Pieces.join("");
}

/**
 * 空いた実行枠へ待機中の処理を移す
 * 走査・再配置する待機数 Q と起動処理の総費用 S に対し O(Q + S)
 */
function StartPending(): void {
	// 待機列の先頭からの走査
	while(PendingHead < PendingProcesses.length) {
		const Pending: PendingProcess = PendingProcesses[PendingHead];
		// 取消済の場合
		if(!Pending.IsQueued) {
			++PendingHead;
			--DiscardedPending;
			continue;
		}
		// 実行枠が無い場合の走査打切
		if(ActiveProcesses) break;
		// 待機状態と計数の更新
		++PendingHead;
		Pending.IsQueued = false;
		if(Pending.IsStartSuccessful()) ++ActiveProcesses;
	}
	// 消費済先頭の一括除去に依る配列移動の償却線形化
	if(PendingHead == PendingProcesses.length) {
		PendingProcesses.length = 0;
		PendingHead = 0;
		DiscardedPending = 0;
	} else if(
		PendingHead + DiscardedPending > MaxRetainedHead && PendingHead + DiscardedPending << 1 > PendingProcesses.length - 1
	) {
		const Queued: PendingProcess[] =
		PendingProcesses.slice(PendingHead).filter((Pending: PendingProcess): boolean => Pending.IsQueued);
		// 有効な待機処理だけの再配置
		PendingProcesses.length = 0;
		PendingProcesses.push(...Queued);
		PendingHead = 0;
		DiscardedPending = 0;
	}
	// 終了
	return;
}

// 子プロセスへ渡す環境変数（整形仕様 11.4）
const PassThrough: Set<string> =
new Set(["HOME", "LANG", "LC_ALL", "LC_CTYPE", "SYSTEMROOT", "TEMP", "TMP", "TMPDIR", "USERPROFILE", "WINDIR"]);

/**
 * 子プロセスの起動・受信・取消・後始末を完結させる
 * 入力長 N，キー長 K，受信出力長 M と要求数 Q に対し合計 O(N + K + M + Q)，子プロセス内の整形処理は含まない
 * @param BinaryPath 実行ファイルの絶対パス
 * @param Input 改行様式を保持し，保存時と同じエンコーディングでエンコードした入力
 * @param Key ドキュメントを識別するキー
 * @param Lang 言語の識別子
 * @param MaxChars 行幅
 * @param Token 取消の合図
 * @param Channel 起動と受信の問題を記録する出力パネル
 * @return 完了結果又は適用しない終了の理由
 */
export function RunFormatter(
	BinaryPath: string,
	Input: Buffer,
	Key: string,
	Lang: string,
	MaxChars: number,
	Token: CancellationToken,
	Channel: Pick<OutputChannel, "appendLine">
): Promise<ProcessResult> {
	// 取消済の要求は同じドキュメントの先行要求と実行枠へ影響させない
	if(Token.isCancellationRequested) return Promise.resolve({ Kind: "cancelled" });
	// 実行枠を待機し，子プロセス終了後に購読とドキュメント状態を解除する `Promise` の返戻
	return new Promise(
		(Resolve: (Val: ProcessResult|PromiseLike<ProcessResult>) => void): void => {
			// 標準出力と標準エラーの受信列・出力上限
			const StdoutChunks: Buffer[] = [], StderrChunks: Buffer[] = [], StdoutMax: number = MaxInputBytes, StderrMax: number = 0X400000; // コマンドラインの出力上限と標準エラーの受信上限 (4 MiB)
			let StdoutSize: number = 0, StderrSize: number = 0, StderrEnd: number = 0, IsStderrCut: boolean = false;
			let IsAborted: boolean = false, IsOverflowed: boolean = false, IsSettled: boolean = false, IsStarted: boolean = false;
			let HasExited: boolean = false, HasStandardStreams: boolean = false, Child: ChildProcess.ChildProcess|undefined;
			let TerminationTimeout: NodeJS.Timeout|undefined, Cancellation: { dispose(): unknown }|undefined;
			let Pending: PendingProcess|undefined, QueuedInput: Buffer|undefined = Input, ReservedBytes: number = 0;
			// 結果を呼出元へ返し，子プロセスの終了確認後に実行枠を解放する
			const Finish: (Result: ProcessResult) => void = (Result: ProcessResult): void => {
				// 実際に終了した子プロセスの実行枠の返却
				const HasReleasedSlot: boolean = IsStarted && (HasExited || !Child);
				if(HasReleasedSlot) {
					IsStarted = false;
					--ActiveProcesses;
				}
				// 起動して居ない取消又は実際の終了で予約した入力枠を返す
				if((HasReleasedSlot || !IsStarted) && ReservedBytes) {
					PendingBytes -= ReservedBytes;
					ReservedBytes = 0;
				}
				if(IsSettled) {
					if(HasReleasedSlot) StartPending();
					// 確定済の場合の終了
					return;
				}
				// 終了猶予と取消購読の解除
				IsSettled = true;
				if(TerminationTimeout) clearTimeout(TerminationTimeout);
				Cancellation?.dispose();
				// ドキュメント別取消登録の解除
				if(Running.get(Key) === Abort) Running.delete(Key);
				// 呼出元への結果確定と次処理の起動
				Resolve(Result);
				StartPending();
				// 終了
				return;
			};
			// 応答しない子プロセスを終了猶予後に強制停止する
			const StopChild: () => void = (): void => {
				// 子プロセスが無いか停止を要求済の場合の終了
				if(!Child || TerminationTimeout) return;
				// 通常の停止要求
				try {
					Child.kill();
				} catch(E: unknown) {
					Channel.appendLine(ForDisplay(`formatter stop failed: ${E instanceof Error ? E.message : String(E)}`));
				}
				// 同期終了時の返戻
				if(IsSettled) return;
				// 終了猶予後の強制停止と結果確定
				TerminationTimeout = setTimeout(
					(): void => {
						// 失敗の通知を伴う処理の実行
						try {
							Child?.kill("SIGKILL");
						} catch(E: unknown) {
							Channel.appendLine(ForDisplay(`formatter force stop failed: ${E instanceof Error ? E.message : String(E)}`));
						}
						Finish({ Kind: IsOverflowed ? "overflow" : "cancelled" });
						// 終了
						return;
					},
					TerminationGraceMs
				);
				// 終了
				return;
			};
			// 待機又は実行中の処理を取り消す
			const Abort: () => void = (): void => {
				// 確定済の場合の終了
				if(IsSettled) return;
				// 取消状態の記録と起動済子プロセスの停止
				IsAborted = true;
				if(Child) StopChild();
				else {
					// 待機列内の状態と計数の更新
					if(Pending?.IsQueued) {
						Pending.IsQueued = false;
						++DiscardedPending;
					}
					// 保持入力の解放と取消結果の確定
					QueuedInput = undefined;
					Finish({ Kind: "cancelled" });
				}
				// 終了
				return;
			};
			// 待機処理を起動し，実行枠を取得したかを返す
			const IsStartSuccessful: () => boolean = (): boolean => {
				// 確定済で実行枠を取得しない事の返戻
				if(IsSettled) return false;
				// 起動状態の記録と入力所有権の移動及び解放済時の取消確定
				IsStarted = true;
				const ProcessInput: Buffer|undefined = QueuedInput;
				QueuedInput = undefined;
				if(!ProcessInput) {
					queueMicrotask((): void => Finish({ Kind: "cancelled" }));
					// 実行枠を取得し，非同期の完了処理で解放する事の返戻
					return true;
				}
				// 子環境構築とフォーマッター起動（解析期限はコマンドラインの各解析へ委ねる）
				const ChildEnvironment: NodeJS.ProcessEnv = Object.fromEntries(
					Object.entries(process.env).filter(
						// Windows の環境変数名は大文字・小文字を区別しない
						([Name]: [string, string|undefined]): boolean => PassThrough.has(process.platform === "win32" ? Name.toUpperCase() : Name)
					)
				);
				try {
					Child = ChildProcess.spawn(BinaryPath, ["--stdin", "--chars", String(MaxChars), "--lang", Lang], { env: ChildEnvironment });
				} catch(E: unknown) {
					// 起動失敗の説明と記録
					Channel.appendLine(ForDisplay(`spawn failed: ${E instanceof Error ? E.message : String(E)}`));
					const ErrorCode: string|undefined =
					typeof E === "object" && E !== null && "code" in E && typeof E.code === "string" ? E.code : undefined;
					queueMicrotask((): void => Finish(IsAborted ? { Kind: "cancelled" } : { Kind: "spawnError", ErrorCode }));
					// 実行枠を取得し，非同期の完了処理で解放する事の返戻
					return true;
				}
				// 起動直後のエラーと終了を，標準入出力へアクセスする前に購読する
				Child.on(
					"error",
					(Error: NodeJS.ErrnoException): void => {
						// 起動失敗後の終了イベントを含む結果の１度だけの確定
						Channel.appendLine(ForDisplay(`spawn failed: ${Error.message}`));
						Finish(IsAborted ? { Kind: "cancelled" } : { Kind: "spawnError", ErrorCode: Error.code });
						// 終了
						return;
					}
				);
				Child.on(
					"close",
					(Code: number|null, Signal: NodeJS.Signals|null): void => {
						// 対象の状態の更新
						HasExited = true;
						if(IsSettled) {
							Finish({ Kind: "cancelled" });
							// 確定済の結果を保っての終了
							return;
						}
						// 取消又は正常終了の振分
						if(IsAborted) Finish({ Kind: IsOverflowed ? "overflow" : "cancelled" });
						else if(!HasStandardStreams) Finish({ Kind: "spawnError", ErrorCode: undefined });
						else {
							// 正常終了結果の構築
							Finish(
								{
									Kind: "completed",
									Code,
									Signal,
									Stdout: !(Code ?? 1) ? Buffer.concat(StdoutChunks, StdoutSize) : Buffer.alloc(0), // 終了コード無は失敗扱
									Stderr: DecodeDiagnostics(Buffer.concat(StderrChunks, StderrSize).subarray(0, IsStderrCut ? StderrEnd : StderrSize))
								}
							);
						}
						// 終了
						return;
					}
				);
				// 起動に失敗してパイプが無く，終了イベントで枠と予約量を返す場合の返戻
				if(!Child.stdin || !Child.stdout || !Child.stderr) return true;
				HasStandardStreams = true;
				// 子プロセスの出力イベント購読
				Child.stdout.on(
					"data",
					(Chunk: Buffer): void => {
						// 標準出力の受信と上限検査
						StdoutSize += Chunk.length;
						if(StdoutSize > StdoutMax) {
							if(!IsOverflowed) Channel.appendLine(`output exceeded ${StdoutMax} bytes; stopped`);
							IsOverflowed = true;
							Abort();
							// 出力上限を超過した場合の終了
							return;
						}
						StdoutChunks.push(Chunk);
						// 終了
						return;
					}
				);
				Child.stderr.on(
					"data",
					(Chunk: Buffer): void => {
						// 標準エラー受信上限到達後の終了
						if(IsStderrCut) return;
						// 上限以内の受信範囲と，受信片を跨ぐ最後の完全な行の終端
						const Kept: Buffer = Chunk.subarray(0, StderrMax - StderrSize), Tail: number = Kept.lastIndexOf(0X0A); // LF のバイト値
						if(Tail > -1) StderrEnd = StderrSize + Tail + 1;
						StderrSize += Kept.length;
						if(Kept.length) StderrChunks.push(Kept);
						if(Kept.length < Chunk.length) {
							// 未終端の末尾行は保存済の受信片も含めて除き，以後の受信を保存しない
							IsStderrCut = true;
							Channel.appendLine(`warnings exceeded ${StderrMax} bytes; the rest is dropped`);
						}
						// 終了
						return;
					}
				);
				// 標準入力のエラー購読と送信
				Child.stdin.on("error", (Error: Error): void => Channel.appendLine(ForDisplay(`shavefmt stdin error: ${Error.message}`)));
				Child.stdin.end(ProcessInput);
				// 実行枠を取得して処理を起動した事の返戻
				return true;
			};
			// 同じドキュメントの直前処理の取消
			Running.get(Key)?.();
			// 待機上限の検査
			const Charge: number = Math.max(MinRequestBytes, Input.length);
			if(PendingBytes + Charge > MaxPendingBytes) {
				// 上限超過入力の解放と混雑結果の確定
				QueuedInput = undefined;
				Finish({ Kind: "busy" });
				// 待機上限を超過した場合の終了
				return;
			}
			// 待機情報と取消関数の登録
			ReservedBytes = Charge;
			Pending = { IsQueued: true, IsStartSuccessful };
			Running.set(Key, Abort);
			// 待機列と計数の更新
			PendingProcesses.push(Pending);
			PendingBytes += Charge;
			// 取消購読と後始末用参照の登録
			const Subscription: { dispose(): unknown } = Token.onCancellationRequested(Abort);
			Cancellation = Subscription;
			// 同期確定時の購読解除
			if(IsSettled) Subscription.dispose();
			// 購読中に取消状態へ変わり，通知が未到着の場合も起動前に解放する
			if(Token.isCancellationRequested) Abort();
			// 実行枠が有る場合の起動
			StartPending();
			// 終了
			return;
		}
	);
}
