import * as vscode from 'vscode';

const opener = /(^|[^.\w])html\s*\{/g;

export function htmlBlockAt(text: string, offset: number): boolean {
  const starts: number[] = [];
  opener.lastIndex = 0;
  for (let m = opener.exec(text); m && m.index < offset; m = opener.exec(text)) {
    starts.push(m.index + m[0].length);
  }
  for (let i = starts.length - 1; i >= 0; i--) {
    let depth = 0;
    let closed = false;
    for (let p = starts[i]; p < offset; p++) {
      const c = text[p];
      if (c === '{') {
        depth++;
      } else if (c === '}') {
        if (depth === 0) {
          closed = true;
          break;
        }
        depth--;
      }
    }
    if (!closed) {
      return true;
    }
  }
  return false;
}

export const documentSnippet = [
  '<!DOCTYPE html>',
  '<html lang="${1:en}">',
  '<head>',
  '\t<meta charset="UTF-8">',
  '\t<meta name="viewport" content="width=device-width, initial-scale=1.0">',
  '\t<title>${2:Document}</title>',
  '</head>',
  '<body>',
  '\t$0',
  '</body>',
  '</html>',
].join('\n');

class HtmlCompletion implements vscode.CompletionItemProvider {
  provideCompletionItems(document: vscode.TextDocument, position: vscode.Position): vscode.CompletionItem[] {
    const line = document.lineAt(position.line).text.slice(0, position.character);
    const m = /(^|\s)!$/.exec(line);
    if (!m) {
      return [];
    }
    const start = position.translate(0, -1);
    if (!htmlBlockAt(document.getText(), document.offsetAt(start))) {
      return [];
    }
    const item = new vscode.CompletionItem('!', vscode.CompletionItemKind.Snippet);
    item.detail = 'HTML document';
    item.documentation = new vscode.MarkdownString().appendCodeblock(
      documentSnippet.replace(/\$\{\d+:([^}]*)\}/g, '$1').replace(/\$0/g, '').replace(/\t/g, '    '),
      'html'
    );
    item.insertText = new vscode.SnippetString(documentSnippet);
    item.range = new vscode.Range(start, position);
    item.filterText = '!';
    item.sortText = '!';
    item.preselect = true;
    return [item];
  }
}

export function registerHtml(context: vscode.ExtensionContext): void {
  context.subscriptions.push(
    vscode.languages.registerCompletionItemProvider({ language: 'pgt' }, new HtmlCompletion(), '!')
  );
}
