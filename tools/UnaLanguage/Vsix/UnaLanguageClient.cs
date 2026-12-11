using System;
using System.Collections.Generic;
using System.ComponentModel.Composition;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.VisualStudio.LanguageServer.Client;
using Microsoft.VisualStudio.Threading;
using Microsoft.VisualStudio.Utilities;

namespace UnaLanguage
{
    /// <summary>
    /// .una を開いたときに、拡張機能に同梱した UnaLanguageServer.exe を起動して LSP で接続する。
    /// </summary>
    [ContentType(UnaContentDefinition.ContentTypeName)]
    [Export(typeof(ILanguageClient))]
    public sealed class UnaLanguageClient : ILanguageClient
    {
        private const string ServerFileName = "UnaLanguageServer.exe";

        public string Name => "UNA Language Server";

        public IEnumerable<string> ConfigurationSections => null;

        public object InitializationOptions => null;

        public IEnumerable<string> FilesToWatch => null;

        public bool ShowNotificationOnInitializeFailed => true;

        public event AsyncEventHandler<EventArgs> StartAsync;

        // ILanguageClient の必須メンバー。サーバーは VS が閉じると自動で終了するので、こちらから停止は要求しない
#pragma warning disable CS0067
        public event AsyncEventHandler<EventArgs> StopAsync;
#pragma warning restore CS0067

        public Task<Connection> ActivateAsync(CancellationToken token)
        {
            string serverPath = GetServerPath();
            if (!File.Exists(serverPath))
            {
                throw new FileNotFoundException("UNA 言語サーバーが見つかりません。拡張機能を入れ直してください。", serverPath);
            }

            var startInfo = new ProcessStartInfo(serverPath)
            {
                RedirectStandardInput = true,
                RedirectStandardOutput = true,
                UseShellExecute = false,
                CreateNoWindow = true,
            };

            var process = new Process { StartInfo = startInfo };
            if (!process.Start())
            {
                return Task.FromResult<Connection>(null);
            }

            // サーバーの標準出力 = VS が読む側、標準入力 = VS が書く側
            var connection = new Connection(process.StandardOutput.BaseStream, process.StandardInput.BaseStream);
            return Task.FromResult(connection);
        }

        public async Task OnLoadedAsync()
        {
            if (StartAsync != null)
            {
                await StartAsync.InvokeAsync(this, EventArgs.Empty);
            }
        }

        public Task OnServerInitializedAsync()
        {
            return Task.CompletedTask;
        }

        public Task<InitializationFailureContext> OnServerInitializeFailedAsync(
            ILanguageClientInitializationInfo initializationState)
        {
            var context = new InitializationFailureContext
            {
                FailureMessage = "UNA 言語サーバーの起動に失敗しました: " + initializationState?.InitializationException?.Message,
            };
            return Task.FromResult(context);
        }

        private static string GetServerPath()
        {
            string extensionDirectory = Path.GetDirectoryName(typeof(UnaLanguageClient).Assembly.Location);
            return Path.Combine(extensionDirectory, "Server", ServerFileName);
        }
    }
}
