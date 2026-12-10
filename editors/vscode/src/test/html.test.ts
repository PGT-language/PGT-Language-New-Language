import * as assert from 'assert';
import * as vscode from 'vscode';
import { htmlBlockAt } from '../html';

suite('html block', () => {
  test('detects the cursor inside html { }', () => {
    const src = 'fn f() string {\n    return html {\n        <style> a { color: red } </style>\n        X\n    }\n}\nY';
    assert.ok(htmlBlockAt(src, src.indexOf('X')));
    assert.ok(htmlBlockAt(src, src.indexOf('color')));
    assert.ok(!htmlBlockAt(src, src.indexOf('Y')));
    assert.ok(!htmlBlockAt(src, src.indexOf('return')));
    assert.ok(!htmlBlockAt('x.html { !', 9));
  });

  test('! expands to a document only inside html { }', async () => {
    const text = 'package main\n\nfn page() string {\n    return html {\n        !\n    }\n}\n\nfn other() {\n    !\n}\n';
    const doc = await vscode.workspace.openTextDocument({ language: 'pgt', content: text });
    const inside = doc.positionAt(text.indexOf('!') + 1);
    const outside = doc.positionAt(text.lastIndexOf('!') + 1);
    const got = await vscode.commands.executeCommand<vscode.CompletionList>(
      'vscode.executeCompletionItemProvider', doc.uri, inside, '!'
    );
    const item = got.items.find((i) => i.label === '!' && i.detail === 'HTML document');
    assert.ok(item);
    assert.ok((item.insertText as vscode.SnippetString).value.startsWith('<!DOCTYPE html>'));
    const none = await vscode.commands.executeCommand<vscode.CompletionList>(
      'vscode.executeCompletionItemProvider', doc.uri, outside, '!'
    );
    assert.ok(!none.items.some((i) => i.detail === 'HTML document'));
  });
});
