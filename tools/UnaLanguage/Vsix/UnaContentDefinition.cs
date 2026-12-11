using System.ComponentModel.Composition;
using Microsoft.VisualStudio.LanguageServer.Client;
using Microsoft.VisualStudio.Utilities;

namespace UnaLanguage
{
    /// <summary>
    /// .una ファイルを UNA 言語のコンテンツタイプとして Visual Studio に登録する。
    /// 言語サーバーと連携するため、基底は CodeRemoteContentDefinition にする。
    /// </summary>
    public static class UnaContentDefinition
    {
        public const string ContentTypeName = "una";

        [Export]
        [Name(ContentTypeName)]
        [BaseDefinition(CodeRemoteContentDefinition.CodeRemoteContentTypeName)]
        internal static ContentTypeDefinition UnaContentType = null;

        [Export]
        [FileExtension(".una")]
        [ContentType(ContentTypeName)]
        internal static FileExtensionToContentTypeDefinition UnaFileExtension = null;
    }
}
