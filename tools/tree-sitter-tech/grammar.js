module.exports = grammar({
  name: 'tech',
  rules: {
    source_file: $ => repeat(choice($.decl, $.func, $.comment)),
    decl: $ => seq('DECL', $.identifier, ':', $.type, optional(seq('=', /[^
]+/))),
    func: $ => seq('FUNC', $.identifier, '(', optional(/[^)]*/), ')', optional(seq(':', $.type)), $.block),
    block: $ => seq('{', repeat(/[^}]/), '}'),
    type: $ => /[A-Za-z_][A-Za-z0-9_]*(<[^>]+>)?/,
    identifier: $ => /[A-Za-z_][A-Za-z0-9_]*/,
    comment: $ => token(seq('#', /.*/))
  }
});
