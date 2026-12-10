import * as assert from 'assert';
import * as vscode from 'vscode';
import { checkCompiler } from '../extension';

suite('PGT extension', () => {
  test('registers the pgt language', async () => {
    const languages = await vscode.languages.getLanguages();
    assert.ok(languages.includes('pgt'));
    assert.ok(languages.includes('pgt-mod'));
  });

  test('reports a missing compiler', () => {
    const problem = checkCompiler('pgt-compiler-that-does-not-exist');
    assert.ok(problem && problem.startsWith('cannot run'));
  });
});
